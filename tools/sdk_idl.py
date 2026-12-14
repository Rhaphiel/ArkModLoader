#!/usr/bin/env python3
"""ArkModLoader Single-Source Contract-Level SDK IDL Engine (M8.6).

Reads authoritative domain contracts from `sdk/idl/manifest.yaml` and `sdk/idl/*.yaml`
and generates / verifies:
  1. All 15 pure C11 public ABI headers under `sdk/c_api/*.h`
  2. `sdk/lua_meta/ark.meta.lua`  — LuaLS (`---@meta`) IDE stubs
  3. `docs/API_REFERENCE.md`      — Unified Lua + C-ABI Markdown API reference
  4. `docs/SDK_PARITY_REPORT.md`  — Automated Lua <-> C-ABI parity coverage report
  5. `LuaFunctionSpec` C++ skeletons (`--emit-lua-skeleton <domain|namespace>`)
  6. Internal Lua registrations, marshalling and ModBus adapters
  7. 1:1 contract audit against C++ Lua registrations

Zero third-party dependencies (pure Python 3.10+ stdlib via `tools/mini_yaml.py`).

Usage:
  python tools/sdk_idl.py                    # Generate all artifacts from sdk/idl/*.yaml
  python tools/sdk_idl.py --check            # Tier-1 / CI verification gate (no writes)
  python tools/sdk_idl.py --emit-lua-skeleton replay
  python tools/sdk_idl.py --report-runtime-coverage
  python tools/sdk_idl.py --self-test        # Run generator & negative contract tests
  python tools/sdk_idl.py --bootstrap-idl    # Re-extract sdk/idl/*.yaml from C/C++ sources
"""

from __future__ import annotations

import argparse
import copy
import pathlib
import re
import sys
from typing import Any, Dict, List, Optional, Sequence, Set, Tuple

ROOT = pathlib.Path(__file__).resolve().parent.parent
IDL_DIR = ROOT / "sdk" / "idl"
MANIFEST_PATH = IDL_DIR / "manifest.yaml"
C_API_DIR = ROOT / "sdk" / "c_api"
OUT_META = ROOT / "sdk" / "lua_meta" / "ark.meta.lua"
OUT_API_MD = ROOT / "docs" / "API_REFERENCE.md"
OUT_PARITY_MD = ROOT / "docs" / "SDK_PARITY_REPORT.md"

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import check_c_abi  # noqa: E402
import gen_lua_api_docs  # noqa: E402
import mini_yaml  # noqa: E402
import sdk_runtime_codegen  # noqa: E402
import sdk_wasm_codegen  # noqa: E402

VALID_TIERS = {"standard", "offline", "privileged"}
VALID_THREADS = {"any", "main_gl"}
VALID_STABILITIES = {"stable", "experimental", "deprecated"}
VALID_CAPABILITIES = {
    "ARK_CAP_NONE",
    "ARK_CAP_VFS_OVERLAY",
    "ARK_CAP_HUD_OVERLAY",
    "ARK_CAP_CUSTOM_CHART",
    "ARK_CAP_TIMELINE_CONTROL",
    "ARK_CAP_ANOMALY_VISUAL",
    "ARK_CAP_STORY_SCRIPT",
    "ARK_CAP_LOCAL_IPC",
    "ARK_CAP_AUDIO_CONTROL",
    "ARK_CAP_SONG_SELECT",
    "ARK_CAP_NET_OBSERVE",
    "ARK_CAP_NET_ROUTE",
    "ARK_CAP_NATIVE_HOOK",
    "ARK_CAP_PLATFORM_UI",
    "ARK_CAP_FILE_IMPORT",
    "ARK_CAP_COMMUNITY_SERVER",
    "ARK_CAP_ENGINE_REFLECT",
}

TIER_TO_CPP = {
    "standard": "LuaAccessTier::Standard",
    "offline": "LuaAccessTier::OfflineOnly",
    "privileged": "LuaAccessTier::Privileged",
}

THREAD_TO_CPP = {
    "any": "LuaThreadAffinity::Any",
    "main_gl": "LuaThreadAffinity::MainGl",
}

STABILITY_TO_CPP = {
    "stable": "LuaApiStability::Stable",
    "experimental": "LuaApiStability::Experimental",
    "deprecated": "LuaApiStability::Deprecated",
}

# Domain layout grouping all 15 C-ABI headers & 44 Lua namespaces cleanly
DOMAIN_PLAN: List[Dict[str, Any]] = [
    {
        "domain": "core",
        "summary": "Core Kernel Host API, Mod Lifecycle, VFS, Registry, Hooks & Event Bus",
        "c_header": "ark_api.h",
        "lua_namespaces": ["", "events", "json", "vfs", "manager", "registry", "hooks"],
        "stability": "stable",
    },
    {
        "domain": "host_vfs",
        "summary": "Layered Host Virtual File System Overlay Service (ark:vfs)",
        "c_header": "ark_host_vfs_api.h",
        "lua_namespaces": [],
        "parity_lua_namespaces": ["vfs"],
        "stability": "stable",
    },
    {
        "domain": "host_lifecycle",
        "summary": "Layered Host Scene & Frame Lifecycle Subscription Service (ark:lifecycle)",
        "c_header": "ark_host_lifecycle_api.h",
        "lua_namespaces": [],
        "parity_lua_namespaces": ["events"],
        "stability": "stable",
    },
    {
        "domain": "host_hook",
        "summary": "Layered Host Native Hooking, RTTI Discovery & Module Introspection Service (ark:hook)",
        "c_header": "ark_host_hook_api.h",
        "lua_namespaces": [],
        "stability": "stable",
    },
    {
        "domain": "host_binding",
        "summary": "Layered Host Binding Profile Queries & Key-Addressed Code Patches Service (ark:binding)",
        "c_header": "ark_host_binding_api.h",
        "lua_namespaces": [],
        "stability": "stable",
    },
    {
        "domain": "host_binding_meta",
        "summary": "Read-only binding class and static bridge metadata (ark:binding_meta)",
        "c_header": "ark_host_binding_meta_api.h",
        "lua_namespaces": [],
        "stability": "stable",
    },
    {
        "domain": "host_lua_bridge",
        "summary": "Layered Host Native-to-Lua Marshalling Bridge Service (ark:lua_bridge)",
        "c_header": "ark_host_lua_bridge_api.h",
        "lua_namespaces": [],
        "stability": "stable",
    },
    {
        "domain": "host_json",
        "summary": "Layered Host RFC 8259 UTF-8 JSON Parser & String Escaper Service (ark:json)",
        "c_header": "ark_host_json_api.h",
        "lua_namespaces": [],
        "parity_lua_namespaces": ["json"],
        "stability": "stable",
    },
    {
        "domain": "capabilities",
        "summary": "Extensible String Capability IDs & 32-bit Legacy Bitmask Projection Service (ark:capabilities)",
        "c_header": "ark_capabilities_api.h",
        "lua_namespaces": [],
        "stability": "stable",
    },
    {
        "domain": "gameplay",
        "summary": "Gameplay State Snapshot, Telemetry, Timing, Custom Note Pipeline & Anomalies",
        "c_header": "ark_gameplay_api.h",
        "lua_namespaces": ["game", "notes", "anomaly"],
        "stability": "stable",
    },
    {
        "domain": "geometry",
        "summary": "3D Camera Projection, Tilted Track Lanes, Meshes & Custom Note Types",
        "c_header": "ark_geometry_api.h",
        "lua_namespaces": [],
        "parity_lua_namespaces": ["game"],
        "stability": "stable",
    },
    {
        "domain": "chart_pipeline",
        "summary": "4-Stage Native Chart Compilation Pipeline, AFF AST, Unlocks & Parser Takeover",
        "c_header": "ark_chart_pipeline_api.h",
        "lua_namespaces": ["chart_pipeline", "aff", "charts", "unlocks", "parser", "object"],
        "stability": "stable",
    },
    {
        "domain": "live_catalog",
        "summary": "Live SongDatabase & PackList Hot Registration",
        "c_header": "ark_live_catalog_api.h",
        "lua_namespaces": ["catalog"],
        "stability": "stable",
    },
    {
        "domain": "input_pipeline",
        "summary": "Multi-Touch Gestures, Dynamic Hitboxes & Input Arbitration",
        "c_header": "ark_input_pipeline_api.h",
        "lua_namespaces": ["input_pipeline"],
        "stability": "stable",
    },
    {
        "domain": "ui_tree",
        "summary": "Cocos2d-x UI Tree Inspector, .csb Patcher, Overlay HUD, FX & Native Settings",
        "c_header": "ark_ui_tree_api.h",
        "lua_namespaces": ["ui", "ui.tree", "ui.csb", "fx", "settings"],
        "stability": "stable",
    },
    {
        "domain": "graphics_media",
        "summary": "GLSL Shaders, Framebuffer Passes, Video & SpecialScene Timeline",
        "c_header": "ark_graphics_media_api.h",
        "lua_namespaces": ["gfx"],
        "stability": "stable",
    },
    {
        "domain": "platform_bridge",
        "summary": "Native OS Dialogs, SAF Pickers, Asset Import & Key-Value Storage",
        "c_header": "ark_platform_bridge_api.h",
        "lua_namespaces": ["platform", "storage"],
        "stability": "stable",
    },
    {
        "domain": "i18n_theme",
        "summary": ".mo Localization, Translation Overrides, Fonts & Themes",
        "c_header": "ark_i18n_theme_api.h",
        "lua_namespaces": ["i18n", "theme"],
        "stability": "stable",
    },
    {
        "domain": "runtime_services",
        "summary": "Kernel Storage, Descriptor Registry, Hook Arbitration, Settings, Catalog, Audio & Game String Services",
        "c_header": "ark_runtime_services_api.h",
        "lua_namespaces": [],
        "parity_lua_namespaces": ["storage", "registry", "hooks", "settings", "audio"],
        "stability": "stable",
    },
    {
        "domain": "live_art",
        "summary": "Multi-Backend Live-Art Engine & Animation Controllers",
        "c_header": "ark_live_art_api.h",
        "lua_namespaces": ["live_art"],
        "stability": "stable",
    },
    {
        "domain": "partners",
        "summary": "Custom Partners & Polymorphic CharacterAbility Skill Engine",
        "c_header": "ark_partner_api.h",
        "lua_namespaces": ["partners"],
        "stability": "stable",
    },
    {
        "domain": "story_vn",
        "summary": "Story Mode, VNScene Extensions & Offline World Mode",
        "c_header": "ark_story_vn_api.h",
        "lua_namespaces": ["story", "world"],
        "stability": "stable",
    },
    {
        "domain": "modes",
        "summary": "Custom Courses, Composable Gameplay Modifiers & Skill Trials",
        "c_header": "ark_modes_api.h",
        "lua_namespaces": ["modes"],
        "stability": "stable",
    },
    {
        "domain": "replay",
        "summary": "Deterministic Replay Recorder, Offline Playback & Ghost Pace Delta",
        "c_header": "ark_replay_api.h",
        "lua_namespaces": ["replay"],
        "stability": "stable",
    },
    {
        "domain": "net",
        "summary": "Sandboxed HTTP Client, Streaming Downloads, Community Server Routing & Server Classification (ark:net)",
        "c_header": "ark_net_api.h",
        "lua_namespaces": ["net"],
        "stability": "stable",
    },
    {
        "domain": "diagnostics",
        "summary": "First-Party Session Logging, Crash Diagnostics Export & Chunked Community Reporter (ark.diagnostics)",
        "c_header": "ark_diagnostics_api.h",
        "lua_namespaces": ["diagnostics"],
        "stability": "stable",
    },
    {
        "domain": "updater",
        "summary": "First-Party Ed25519-Verified Community Self-Updater & On-Device Repackager (ark.updater)",
        "c_header": "ark_updater_api.h",
        "lua_namespaces": ["updater"],
        "stability": "stable",
    },
    {
        "domain": "reflect",
        "summary": "Whitelist-Driven Controlled Engine Reflection & Shadow VTable Hooks (ark.reflect)",
        "c_header": None,
        "lua_namespaces": ["reflect"],
        "stability": "stable",
    },
    {
        "domain": "lua_services",
        "summary": "Lua-Primary Kernel Services (Audio, IPC, Song Select, Scenes, History)",
        "c_header": None,
        "lua_namespaces": [
            "audio", "ipc", "song_select", "play", "results", "scenes", "history", "profile",
        ],
        "stability": "stable",
    },
]

# Explicit curated C-method -> Lua-function parity overrides where names differ idiomatically
EXPLICIT_C_TO_LUA_PARITY: Dict[Tuple[str, str], str] = {
    # ArkHostAPI (v2.0 bootstrap) & layered host tables
    ("ArkHostAPI", "log"): "ark.log",
    ("ArkHostAPI", "get_sandbox_mode"): "ark.get_sandbox_mode",
    ("ArkHostAPI", "get_network_mode"): "ark.net.get_mode",
    ("ArkHostVfsAPI", "mount_file"): "ark.vfs.mount_file",
    ("ArkHostVfsAPI", "mount_directory"): "ark.vfs.mount_dir",
    ("ArkHostVfsAPI", "unmount_mod"): "ark.vfs.clear",
    ("ArkHostLifecycleAPI", "subscribe_scene_enter"): "ark.events.on_scene_enter",
    ("ArkHostLifecycleAPI", "subscribe_scene_exit"): "ark.events.on_scene_exit",
    ("ArkHostLifecycleAPI", "subscribe_frame_tick"): "ark.events.on_frame",
    # ArkGameplayAPI
    ("ArkGameplayAPI", "get_gameplay_snapshot"): "ark.game.get_state",
    ("ArkGameplayAPI", "subscribe_note_judged"): "ark.events.on_note_judged",
    ("ArkGameplayAPI", "play_sfx"): "ark.audio.play_sfx",
    ("ArkGameplayAPI", "launch_song"): "ark.play.launch",
    ("ArkGameplayAPI", "apply_chart_aff"): "ark.game.apply_chart",
    ("ArkGameplayAPI", "seek_to_ms"): "ark.game.seek",
    ("ArkGameplayAPI", "latch_chart_not_saved"): "ark.game.latch_not_saved",
    # ArkGeometryAPI -> ark.game.*
    ("ArkGeometryAPI", "get_viewport"): "ark.game.get_viewport",
    ("ArkGeometryAPI", "project_world_to_screen"): "ark.game.world_to_screen",
    ("ArkGeometryAPI", "screen_to_world_ray"): "ark.game.screen_to_ray",
    ("ArkGeometryAPI", "register_track_lane"): "ark.game.register_track_lane",
    ("ArkGeometryAPI", "remove_track_lane"): "ark.game.remove_track_lane",
    ("ArkGeometryAPI", "set_track_lane_mesh"): "ark.game.set_track_lane_mesh",
    ("ArkGeometryAPI", "set_track_lane_mesh_3d"): "ark.game.set_track_lane_mesh_3d",
    ("ArkGeometryAPI", "clear_track_lane_mesh"): "ark.game.clear_track_lane_mesh",
    ("ArkGeometryAPI", "clear_mod_track_lanes"): "ark.game.clear_track_lanes",
    ("ArkGeometryAPI", "get_track_lane_bounds"): "ark.game.get_track_lane_bounds",
    ("ArkGeometryAPI", "get_track_lane_surface_point"): "ark.game.get_track_lane_surface_point",
    ("ArkGeometryAPI", "raycast_track_lanes"): "ark.game.raycast_track_lanes",
    ("ArkGeometryAPI", "unregister_mod_custom_note_types"): "ark.game.clear_custom_note_types",
    # ArkUiTreeAPI
    ("ArkUiTreeAPI", "get_visible_rect"): "ark.ui.get_visible_rect",
    ("ArkUiTreeAPI", "is_handle_valid"): "ark.ui.is_valid",
    ("ArkUiTreeAPI", "create_draw_node"): "ark.ui.create_draw_node",
    ("ArkUiTreeAPI", "draw_solid_rect"): "ark.ui.draw_solid_rect",
    ("ArkUiTreeAPI", "draw_rect"): "ark.ui.draw_rect",
    ("ArkUiTreeAPI", "create_label"): "ark.ui.create_label",
    ("ArkUiTreeAPI", "set_handle_position"): "ark.ui.set_position",
    ("ArkUiTreeAPI", "set_handle_text"): "ark.ui.set_text",
    ("ArkUiTreeAPI", "remove_handle_node"): "ark.ui.remove",
    ("ArkUiTreeAPI", "is_csb_hook_installed"): "ark.ui.csb.is_hooked",
    ("ArkUiTreeAPI", "register_csb_callback"): "ark.ui.csb.on_load",
    ("ArkUiTreeAPI", "unregister_csb_callback"): "ark.ui.csb.off_load",
    # ArkI18nThemeAPI
    ("ArkI18nThemeAPI", "lookup_translation"): "ark.i18n.tr",
    ("ArkI18nThemeAPI", "set_translation"): "ark.i18n.set",
    ("ArkI18nThemeAPI", "load_mo_bytes"): "ark.i18n.load_mo",
    ("ArkI18nThemeAPI", "register_font_override"): "ark.theme.set_font",
    ("ArkI18nThemeAPI", "activate_theme"): "ark.theme.activate",
    ("ArkI18nThemeAPI", "deactivate_theme"): "ark.theme.deactivate",
    # ArkReplayAPI
    ("ArkReplayAPI", "is_auto_record_enabled"): "ark.replay.is_auto_record",
    ("ArkReplayAPI", "stop_and_save_recording"): "ark.replay.stop_recording",
    ("ArkReplayAPI", "seek_playback"): "ark.replay.seek",
    ("ArkReplayAPI", "get_playback_snapshot"): "ark.replay.get_playback_state",
    ("ArkReplayAPI", "get_ghost_pace"): "ark.replay.get_ghost_pace",
    ("ArkReplayAPI", "get_pb_replay_id"): "ark.replay.get_pb",
    # ArkStoryVnAPI
    ("ArkStoryVnAPI", "is_story_hooked"): "ark.story.is_hooked",
    ("ArkStoryVnAPI", "set_vn_speed"): "ark.story.set_speed",
    ("ArkStoryVnAPI", "get_vn_speed"): "ark.story.get_speed",
    # ArkPartnerSkillAPI
    ("ArkPartnerSkillAPI", "get_status"): "ark.partners.status",
    ("ArkPartnerSkillAPI", "select_custom_partner"): "ark.partners.select_custom",
    ("ArkPartnerSkillAPI", "clear_selected_custom_partner"): "ark.partners.clear_custom_selection",
    ("ArkPartnerSkillAPI", "trigger_cutin"): "ark.partners.trigger_cutin",
    # ArkPlatformBridgeAPI
    ("ArkPlatformBridgeAPI", "show_notice"): "ark.platform.notice",
    ("ArkPlatformBridgeAPI", "show_confirm"): "ark.platform.confirm",
    ("ArkPlatformBridgeAPI", "show_text_input"): "ark.platform.prompt_text",
    ("ArkPlatformBridgeAPI", "pick_directory"): "ark.platform.pick_directory",
    ("ArkPlatformBridgeAPI", "pick_file"): "ark.platform.pick_file",
    ("ArkPlatformBridgeAPI", "extract_zip"): "ark.platform.extract_zip",
    ("ArkPlatformBridgeAPI", "sha256_file"): "ark.platform.sha256_file",
    # ArkModesAPI
    ("ArkModesAPI", "register_course"): "ark.modes.register_course",
    ("ArkModesAPI", "start_course"): "ark.modes.start_course",
    ("ArkModesAPI", "abort_course"): "ark.modes.abort_course",
    ("ArkModesAPI", "register_modifier"): "ark.modes.register_modifier",
    ("ArkModesAPI", "set_modifier_enabled"): "ark.modes.set_modifier",
    ("ArkModesAPI", "is_modifier_enabled"): "ark.modes.is_modifier_enabled",
    ("ArkModesAPI", "clear_active_modifiers"): "ark.modes.clear_modifiers",
    ("ArkModesAPI", "get_score_multiplier"): "ark.modes.get_score_multiplier",
    ("ArkModesAPI", "get_course_state"): "ark.modes.get_course_state",
    # ArkGraphicsMediaAPI
    ("ArkGraphicsMediaAPI", "register_shader"): "ark.gfx.register_shader",
    ("ArkGraphicsMediaAPI", "apply_shader"): "ark.gfx.apply_shader",
    ("ArkGraphicsMediaAPI", "clear_shader"): "ark.gfx.clear_shader",
    # ArkLiveCatalogAPI
    ("ArkLiveCatalogAPI", "register_song"): "ark.catalog.register_song",
    ("ArkLiveCatalogAPI", "unregister_song"): "ark.catalog.unregister_song",
    ("ArkLiveCatalogAPI", "register_pack"): "ark.catalog.register_pack",
    ("ArkLiveCatalogAPI", "unregister_pack"): "ark.catalog.unregister_pack",
    # ArkInputPipelineAPI
    ("ArkInputPipelineAPI", "set_timing_window"): "ark.input_pipeline.set_timing_window",
    ("ArkInputPipelineAPI", "clear_timing_window"): "ark.input_pipeline.clear_timing_window",
}


# -----------------------------------------------------------------------------
# C Header Ordered Extractor (used by --bootstrap-idl to preserve exact layout)
# -----------------------------------------------------------------------------

def _extract_c_header_to_idl(path: pathlib.Path, freeze_v1: bool = False) -> Dict[str, Any]:
    """Losslessly extract a C11 ABI header into ordered IDL declaration entries."""
    raw = path.read_text(encoding="utf-8")
    lines = raw.replace("\r\n", "\n").split("\n")

    guard = ""
    includes: List[str] = []
    doc_lines: List[str] = []

    # Extract header guard, includes, and top-level /** ... */ doc comment
    for ln in lines:
        m_g = re.match(r"^\s*#\s*ifndef\s+(ARK_[A-Z0-9_]+_H)\b", ln)
        if m_g and not guard:
            guard = m_g.group(1)
        m_inc = re.match(r"^\s*#\s*include\s+<([^>]+)>", ln)
        if m_inc:
            includes.append(m_inc.group(1))

    m_doc = re.search(r'extern\s+"C"\s*\{\s*/\*\*(.*?)\*/', raw, re.S)
    if m_doc:
        for dln in m_doc.group(1).split("\n"):
            cleaned = re.sub(r"^\s*\*\s?", "", dln).rstrip()
            doc_lines.append(cleaned)
        while doc_lines and not doc_lines[0]:
            doc_lines.pop(0)
        while doc_lines and not doc_lines[-1]:
            doc_lines.pop()

    # Scan tokens in exact source order after `extern "C" {`
    m_ec = re.search(r'extern\s+"C"\s*\{', raw)
    if not m_ec:
        raise ValueError(f"{path.name}: missing extern \"C\" block")
    body = raw[m_ec.end() :]
    end_idx = body.rfind("#ifdef __cplusplus")
    if end_idx >= 0:
        body = body[:end_idx]

    # Join line continuations and strip comments while scanning top-level items in order
    clean = check_c_abi.join_continued_lines(check_c_abi.strip_c_comments(body))

    decls: List[Dict[str, Any]] = []
    mod_id: Optional[str] = None
    api_name: Optional[str] = None
    is_core = path.name == "ark_api.h"

    # Walk line-by-line preserving exact relative order of #define and C statements
    stmt_buf: List[str] = []
    brace_depth = 0

    def flush_statements() -> None:
        nonlocal stmt_buf
        text = "\n".join(stmt_buf).strip()
        stmt_buf = []
        if not text:
            return
        for stmt in check_c_abi.split_top_level(text, ";"):
            stmt = stmt.strip()
            if not stmt:
                continue
            # 1. typedef enum
            em = re.match(r"^typedef\s+enum\s+([A-Za-z_]\w*)\s*\{(.*)\}\s*([A-Za-z_]\w*)$", stmt, re.S)
            if em:
                ename = em.group(3)
                items: List[Dict[str, Any]] = []
                for it in check_c_abi.split_top_level(em.group(2), ","):
                    it = it.strip()
                    if not it:
                        continue
                    if "=" in it:
                        k, expr = it.split("=", 1)
                        items.append({"name": k.strip(), "value": expr.strip()})
                    else:
                        items.append({"name": it})
                decls.append({"kind": "enum", "name": ename, "values": items})
                continue

            # 2. typedef struct { ... } Name
            sm = re.match(r"^typedef\s+struct\s+([A-Za-z_]\w*)\s*\{(.*)\}\s*([A-Za-z_]\w*)$", stmt, re.S)
            if sm:
                sname = sm.group(3)
                raw_fields = _extract_struct_fields_preserving_names(sm.group(2))
                is_api_table = (
                    len(raw_fields) >= 2
                    and raw_fields[0].get("name") == "api_version"
                    and raw_fields[0].get("type") == "uint32_t"
                    and raw_fields[1].get("name") == "struct_size"
                    and raw_fields[1].get("type") == "uint32_t"
                )
                if is_api_table:
                    methods: List[Dict[str, Any]] = []
                    for f in raw_fields[2:]:
                        methods.append({
                            "name": f["name"],
                            "return_type": f["return_type"],
                            "params": f["params"],
                        })
                    decls.append({"kind": "api_table", "name": sname, "methods": methods})
                else:
                    decls.append({"kind": "struct", "name": sname, "fields": raw_fields})
                continue

            # 3. typedef ret (*Name)(params)
            fm = re.match(r"^typedef\s+(.+?)\(\s*\*\s*([A-Za-z_]\w*)\s*\)\s*\((.*)\)$", stmt, re.S)
            if fm:
                decls.append({
                    "kind": "callback",
                    "name": fm.group(2),
                    "return_type": check_c_abi.normalize_ws(fm.group(1)),
                    "params": _normalize_param_list(fm.group(3)),
                })
                continue

            # 4. typedef struct Foo Foo (opaque)
            om = re.match(r"^typedef\s+struct\s+([A-Za-z_]\w*)\s+([A-Za-z_]\w*)$", stmt)
            if om:
                decls.append({"kind": "opaque", "name": om.group(2)})
                continue

            # 5. typedef <type> Alias
            am = re.match(r"^typedef\s+([A-Za-z_][\w\s\*]*?)\s+([A-Za-z_]\w*)$", stmt)
            if am:
                decls.append({
                    "kind": "alias",
                    "name": am.group(2),
                    "target": check_c_abi.normalize_ws(am.group(1)),
                })
                continue

            raise ValueError(f"{path.name}: unhandled declaration: {stmt[:80]}")

    for line in clean.splitlines():
        s = line.strip()
        if not s:
            continue
        if brace_depth == 0 and s.startswith("#"):
            flush_statements()
            m_def = re.match(r"^#\s*define\s+(ARK_[A-Z0-9_]+)(\([^)]*\))?(?:\s+(.*))?$", s)
            if m_def:
                mname = m_def.group(1)
                mparams = m_def.group(2)
                mval = (m_def.group(3) or "").strip()
                if mname.endswith("_H") and not mval and mparams is None:
                    continue
                if mname.endswith("_API_MOD_ID") and mval.startswith('"') and mval.endswith('"'):
                    mod_id = mval[1:-1]
                if mname.endswith("_API_NAME") and mval.startswith('"') and mval.endswith('"'):
                    api_name = mval[1:-1]
                if freeze_v1 and is_core:
                    if mname == "ARK_API_VERSION_MAJOR":
                        mval = "1u"
                    elif mname == "ARK_API_VERSION_MINOR":
                        mval = "0u"
                entry: Dict[str, Any] = {"kind": "macro", "name": mname}
                if mparams is not None:
                    entry["params"] = mparams[1:-1].strip()
                entry["value"] = check_c_abi.normalize_ws(mval)
                decls.append(entry)
            continue
        brace_depth += s.count("{") - s.count("}")
        stmt_buf.append(line)
        if brace_depth == 0 and s.endswith(";"):
            flush_statements()
    flush_statements()

    header_doc = "\n".join(doc_lines)
    if freeze_v1 and is_core:
        header_doc = header_doc.replace(
            "Core C-ABI Contract (v0.7, pre-1.0 evolving)",
            "Core C-ABI Contract (v1.0 — Frozen Stable ABI, M8.6)",
        ).replace(
            "Freeze to v1.0 remains deferred until post-dogfooding & IDL convergence (`M8.6`); C11\n   hygiene and compile-time layout assertions (`ark_abi_assertions.h`) stay enforced continuously.",
            "Frozen at v1.0 (`0x00010000`) via single-source contract IDL (`sdk/idl/core.yaml`, M8.6).\n   All future 1.x changes are strictly additive with monotonic minor version bumps.",
        )

    out: Dict[str, Any] = {
        "header": path.name,
        "guard": guard,
        "includes": includes,
    }
    if is_core:
        out["is_core_header"] = True
        out["version"] = "1.0" if freeze_v1 else "0.7"
    else:
        if mod_id is not None:
            out["mod_id"] = mod_id
        if api_name is not None:
            out["api_name"] = api_name
        # Derive version string from macro
        ver_val = None
        for d in decls:
            if d["kind"] == "macro" and d["name"].endswith("_API_VERSION"):
                ver_val = check_c_abi.eval_c_int_expr(d["value"], {})
                break
        if isinstance(ver_val, int):
            out["version"] = f"{ver_val >> 16}.{ver_val & 0xFFFF}"
    if header_doc:
        out["doc"] = header_doc
    out["declarations"] = decls
    return out


def _normalize_param_list(raw: str) -> str:
    s = re.sub(r"\s+", " ", raw.strip())
    s = re.sub(r"\s*,\s*", ", ", s)
    s = re.sub(r"\s*\*\s*", "* ", s)
    s = re.sub(r"\*\s+\*", "**", s)
    s = re.sub(r"\*\s+const\b", "* const", s)
    s = re.sub(r"\s+\)", ")", s)
    s = re.sub(r"\(\s+", "(", s)
    return s.strip() or "void"


def _extract_struct_fields_preserving_names(body: str) -> List[Dict[str, Any]]:
    fields: List[Dict[str, Any]] = []
    for stmt in check_c_abi.split_top_level(body, ";"):
        stmt = stmt.strip()
        if not stmt:
            continue
        fn_m = re.match(r"^(.+?)\(\s*\*\s*([A-Za-z_]\w*)\s*\)\s*\((.*)\)$", stmt, re.S)
        if fn_m:
            fields.append({
                "name": fn_m.group(2),
                "kind": "fnptr",
                "return_type": check_c_abi.normalize_ws(fn_m.group(1)),
                "params": _normalize_param_list(fn_m.group(3)),
            })
            continue
        decls = check_c_abi.split_top_level(stmt, ",")
        if len(decls) > 1:
            first = decls[0].strip()
            m0 = re.match(r"^(.+?)\s+(\**\s*)([A-Za-z_]\w*)(\[[^\]]*\])?$", first)
            if not m0:
                raise ValueError(f"Cannot parse multi-declarator field: {stmt}")
            base_type = check_c_abi.normalize_ws(m0.group(1))
            for idx, d in enumerate(decls):
                d = d.strip()
                if idx == 0:
                    stars, fname, arr = m0.group(2).strip(), m0.group(3), m0.group(4) or ""
                else:
                    md = re.match(r"^(\**\s*)([A-Za-z_]\w*)(\[[^\]]*\])?$", d)
                    if not md:
                        raise ValueError(f"Cannot parse multi-declarator tail: {stmt}")
                    stars, fname, arr = md.group(1).strip(), md.group(2), md.group(3) or ""
                full_t = check_c_abi.normalize_ws(f"{base_type} {stars}".strip())
                entry: Dict[str, Any] = {"name": fname, "type": full_t}
                if arr:
                    entry["array"] = arr[1:-1].strip()
                fields.append(entry)
            continue
        m = re.match(r"^(.+?)\s*(\**\s*)([A-Za-z_]\w*)\s*(\[[^\]]*\])?$", stmt)
        if not m:
            raise ValueError(f"Cannot parse struct field: {stmt}")
        full_t = check_c_abi.normalize_ws(f"{m.group(1).strip()} {m.group(2).strip()}".strip())
        entry = {"name": m.group(3), "type": full_t}
        if m.group(4):
            entry["array"] = m.group(4)[1:-1].strip()
        fields.append(entry)
    return fields


# -----------------------------------------------------------------------------
# Bootstrap IDL Writer (`--bootstrap-idl`)
# -----------------------------------------------------------------------------

def bootstrap_idl(freeze_v1: bool = True) -> int:
    _, current, _ = load_idl()
    if any(ns.get("registrations") for mod in current for ns in mod.get("lua", {}).get("namespaces", [])):
        print("[FAIL] SDK IDL now defines runtime bindings. Edit sdk/idl and regenerate with tools/sdk_idl.py.",
              file=sys.stderr)
        return 1
    IDL_DIR.mkdir(parents=True, exist_ok=True)
    lua_namespaces, root_constants = gen_lua_api_docs.parse_bindings()

    # Build lookup of all Lua full names ("ark.<ns>.<fn>" or "ark.<fn>")
    all_lua_fns: Set[str] = set()
    lua_fns_by_ns: Dict[str, Set[str]] = {}
    for ns_path, ns in lua_namespaces.items():
        prefix = "ark" if ns_path == "" else f"ark.{ns_path}"
        fn_set = {f.name for f in ns.functions}
        lua_fns_by_ns[ns_path] = fn_set
        for fn in fn_set:
            all_lua_fns.add(f"{prefix}.{fn}")

    # Verify DOMAIN_PLAN covers every C header and every Lua namespace cleanly
    planned_headers = {d["c_header"] for d in DOMAIN_PLAN if d["c_header"]}
    actual_headers = {p.name for p in C_API_DIR.glob("ark_*.h") if p.name != "ark_abi_assertions.h"}
    if planned_headers != actual_headers:
        print(f"[FAIL] Header mismatch: planned={planned_headers ^ actual_headers}", file=sys.stderr)
        return 1

    planned_ns = {ns for d in DOMAIN_PLAN for ns in d["lua_namespaces"]}
    actual_ns = set(lua_namespaces.keys())
    if planned_ns != actual_ns:
        print(f"[FAIL] Lua namespace mismatch: {planned_ns ^ actual_ns}", file=sys.stderr)
        return 1

    manifest_modules: List[str] = []
    # Pass 1: extract all C-ABI sections and build the complete lua_to_c reverse index
    lua_to_c: Dict[str, str] = {}
    extracted_c_apis: Dict[str, Dict[str, Any]] = {}
    for spec in DOMAIN_PLAN:
        dom = spec["domain"]
        manifest_modules.append(f"{dom}.yaml")
        if not spec["c_header"]:
            continue
        c_idl = _extract_c_header_to_idl(C_API_DIR / spec["c_header"], freeze_v1=freeze_v1)
        candidate_ns = list(spec["lua_namespaces"]) + list(spec.get("parity_lua_namespaces", []))
        for decl in c_idl["declarations"]:
            if decl["kind"] != "api_table":
                continue
            tname = decl["name"]
            for m in decl["methods"]:
                mname = m["name"]
                matched_lua: Optional[str] = EXPLICIT_C_TO_LUA_PARITY.get((tname, mname))
                if matched_lua and matched_lua not in all_lua_fns:
                    matched_lua = None
                if not matched_lua:
                    for nsp in candidate_ns:
                        if mname in lua_fns_by_ns.get(nsp, set()):
                            prefix = "ark" if nsp == "" else f"ark.{nsp}"
                            matched_lua = f"{prefix}.{mname}"
                            break
                if matched_lua:
                    m["lua_equiv"] = matched_lua
                    lua_to_c.setdefault(matched_lua, f"{tname}.{mname}")
        extracted_c_apis[dom] = c_idl

    # Pass 2: assemble domain YAML documents with complete cross-domain c_equiv back-links
    domain_docs: List[Tuple[str, Dict[str, Any]]] = []
    for spec in DOMAIN_PLAN:
        dom = spec["domain"]
        doc: Dict[str, Any] = {
            "domain": dom,
            "summary": spec["summary"],
            "stability": spec["stability"],
        }
        if dom in extracted_c_apis:
            doc["c_api"] = extracted_c_apis[dom]

        if spec["lua_namespaces"]:
            lua_block: Dict[str, Any] = {}
            if dom == "core" and root_constants:
                lua_block["root_constants"] = [
                    {"name": cname, "type": ctype} for cname, ctype in root_constants
                ]
            ns_entries: List[Dict[str, Any]] = []
            for nsp in spec["lua_namespaces"]:
                ns = lua_namespaces[nsp]
                ns_dict: Dict[str, Any] = {
                    "path": nsp,
                    "since": ns.since,
                    "doc": ns.doc,
                    "source_files": list(ns.source_files),
                }
                if dom in extracted_c_apis:
                    for decl in doc["c_api"]["declarations"]:
                        if decl["kind"] == "api_table":
                            ns_dict["c_abi_table"] = decl["name"]
                            break
                else:
                    ns_dict["c_abi_status"] = "lua_only"
                if ns.extra_fields:
                    ns_dict["extra_fields"] = [
                        {"name": n, "type": t, "doc": d} for n, t, d in ns.extra_fields
                    ]
                fn_list: List[Dict[str, Any]] = []
                prefix = "ark" if nsp == "" else f"ark.{nsp}"
                for f in ns.functions:
                    fdict: Dict[str, Any] = {
                        "name": f.name,
                        "c_fn": f.c_fn,
                        "capability": f.capability,
                        "tier": f.tier,
                        "thread": f.thread,
                        "since": f.since,
                        "stability": f.stability,
                        "auto_gate": f.auto_gate,
                    }
                    if f.signature:
                        fdict["signature"] = f.signature
                    if f.doc:
                        fdict["doc"] = f.doc
                    if len(ns.source_files) > 1:
                        fdict["source_file"] = f.source_file
                    full_name = f"{prefix}.{f.name}"
                    if full_name in lua_to_c:
                        fdict["c_equiv"] = lua_to_c[full_name]
                    fn_list.append(fdict)
                ns_dict["functions"] = fn_list
                ns_entries.append(ns_dict)
            lua_block["namespaces"] = ns_entries
            doc["lua"] = lua_block

        domain_docs.append((dom, doc))

    manifest = {
        "idl_schema": 1,
        "c_abi_version": "1.0" if freeze_v1 else "0.7",
        "c_abi_frozen": bool(freeze_v1),
        "lua_sdk_version": "1.0" if freeze_v1 else "0.7",
        "modules": manifest_modules,
    }
    MANIFEST_PATH.write_text(
        "# ArkModLoader Single-Source SDK Contract IDL Manifest (M8.6)\n"
        "# Edit domain files in sdk/idl/*.yaml, then run `python tools/sdk_idl.py`.\n\n"
        + mini_yaml.dump_yaml(manifest),
        encoding="utf-8",
    )
    for dom, doc in domain_docs:
        out_path = IDL_DIR / f"{dom}.yaml"
        out_path.write_text(
            f"# ArkModLoader SDK Contract IDL — Domain: {dom}\n"
            f"# Authoritative source for C-ABI header, LuaLS stubs, API docs & parity checks.\n\n"
            + mini_yaml.dump_yaml(doc),
            encoding="utf-8",
        )
    print(f"[BOOTSTRAP] Wrote sdk/idl/manifest.yaml and {len(domain_docs)} domain YAML files.")
    return 0


# -----------------------------------------------------------------------------
# IDL Loader & Contract Validator
# -----------------------------------------------------------------------------

def load_idl(idl_dir: pathlib.Path = IDL_DIR, verify_pyyaml: bool = False) -> Tuple[Dict[str, Any], List[Dict[str, Any]], List[str]]:
    errors: List[str] = []
    manifest_file = idl_dir / "manifest.yaml"
    if not manifest_file.is_file():
        return {}, [], [f"Missing IDL manifest: {manifest_file}"]

    manifest_raw = manifest_file.read_text(encoding="utf-8")
    manifest = mini_yaml.load_yaml(manifest_raw)
    if not isinstance(manifest, dict) or manifest.get("idl_schema") != 1:
        errors.append("manifest.yaml: expected mapping with idl_schema: 1")
        return {}, [], errors

    pyyaml_mod = None
    if verify_pyyaml:
        try:
            import yaml as _yaml  # type: ignore
            pyyaml_mod = _yaml
        except ImportError:
            pyyaml_mod = None
        if pyyaml_mod is not None and pyyaml_mod.safe_load(manifest_raw) != manifest:
            errors.append("manifest.yaml: mini_yaml parse differs from PyYAML")

    modules: List[Dict[str, Any]] = []
    seen_domains: Set[str] = set()
    for mod_rel in manifest.get("modules", []):
        mpath = idl_dir / mod_rel
        if not mpath.is_file():
            errors.append(f"manifest.yaml references missing module: {mod_rel}")
            continue
        raw = mpath.read_text(encoding="utf-8")
        data = mini_yaml.load_yaml(raw)
        if pyyaml_mod is not None and pyyaml_mod.safe_load(raw) != data:
            errors.append(f"{mod_rel}: mini_yaml parse differs from PyYAML")
        if not isinstance(data, dict) or "domain" not in data:
            errors.append(f"{mod_rel}: missing top-level 'domain'")
            continue
        dom = str(data["domain"])
        if dom in seen_domains:
            errors.append(f"Duplicate domain '{dom}' in {mod_rel}")
        seen_domains.add(dom)
        data["_file"] = mod_rel
        modules.append(data)

    return manifest, modules, errors


def validate_idl(manifest: Dict[str, Any], modules: List[Dict[str, Any]]) -> List[str]:
    errors: List[str] = []
    seen_headers: Set[str] = set()
    seen_tables: Set[str] = set()
    c_methods_index: Set[str] = set()
    lua_fns_index: Set[str] = set()
    seen_lua_ns: Set[str] = set()

    # Pass 1: structural & enum validation + symbol indexing
    for mod in modules:
        dom = mod.get("domain", "<unknown>")
        dom_stab = mod.get("stability", "stable")
        if dom_stab not in VALID_STABILITIES:
            errors.append(f"{dom}: invalid domain stability '{dom_stab}'")

        c_api = mod.get("c_api")
        if c_api:
            hdr = c_api.get("header", "")
            guard = c_api.get("guard", "")
            if not hdr or not hdr.endswith(".h"):
                errors.append(f"{dom}: c_api.header must end with .h")
            elif hdr in seen_headers:
                errors.append(f"{dom}: duplicate C header '{hdr}'")
            seen_headers.add(hdr)
            if not guard or not re.match(r"^ARK_[A-Z0-9_]+_H$", guard):
                errors.append(f"{dom}: invalid c_api.guard '{guard}'")
            for decl in c_api.get("declarations", []):
                kind = decl.get("kind")
                name = decl.get("name", "")
                if not name:
                    errors.append(f"{dom}: c_api declaration missing name")
                    continue
                if kind == "api_table":
                    if name in seen_tables:
                        errors.append(f"{dom}: duplicate C API table '{name}'")
                    seen_tables.add(name)
                    seen_m: Set[str] = set()
                    for m in decl.get("methods", []):
                        mn = m.get("name", "")
                        if not mn or mn in seen_m:
                            errors.append(f"{dom}: invalid/duplicate method '{mn}' in {name}")
                        seen_m.add(mn)
                        c_methods_index.add(f"{name}.{mn}")
                    if name == "ArkHostAPI" and manifest.get("host_api_frozen"):
                        max_methods = int(manifest.get("host_api_max_methods", 18))
                        if len(decl.get("methods", [])) > max_methods:
                            errors.append(
                                f"{dom}: ADR-005 violation — ArkHostAPI is permanently frozen at "
                                f"{max_methods} bootstrap methods (found {len(decl.get('methods', []))}); "
                                "publish new host capabilities as layered ModBus service tables instead"
                            )

        lua_block = mod.get("lua")
        if lua_block:
            for ns in lua_block.get("namespaces", []):
                nsp = str(ns.get("path", ""))
                if nsp in seen_lua_ns:
                    errors.append(f"{dom}: duplicate Lua namespace '{nsp}'")
                seen_lua_ns.add(nsp)
                prefix = "ark" if nsp == "" else f"ark.{nsp}"
                seen_f: Set[str] = set()
                for fn in ns.get("functions", []):
                    fname = fn.get("name", "")
                    if not fname or fname in seen_f:
                        errors.append(f"{dom}: invalid/duplicate Lua function '{prefix}.{fname}'")
                    seen_f.add(fname)
                    lua_fns_index.add(f"{prefix}.{fname}")
                    cap = fn.get("capability", "ARK_CAP_NONE")
                    if cap not in VALID_CAPABILITIES:
                        errors.append(f"{dom}: {prefix}.{fname} invalid capability '{cap}'")
                    tier = fn.get("tier", "standard")
                    if tier not in VALID_TIERS:
                        errors.append(f"{dom}: {prefix}.{fname} invalid tier '{tier}'")
                    thread = fn.get("thread", "main_gl")
                    if thread not in VALID_THREADS:
                        errors.append(f"{dom}: {prefix}.{fname} invalid thread '{thread}'")
                    stab = fn.get("stability", dom_stab)
                    if stab not in VALID_STABILITIES:
                        errors.append(f"{dom}: {prefix}.{fname} invalid stability '{stab}'")

    # Pass 2: cross-reference integrity (`lua_equiv` and `c_equiv`)
    for mod in modules:
        dom = mod.get("domain", "<unknown>")
        c_api = mod.get("c_api")
        if c_api:
            for decl in c_api.get("declarations", []):
                if decl.get("kind") == "api_table":
                    tname = decl["name"]
                    for m in decl.get("methods", []):
                        leq = m.get("lua_equiv")
                        if leq and leq not in lua_fns_index:
                            errors.append(f"{dom}: {tname}.{m['name']} has dangling lua_equiv '{leq}'")
        lua_block = mod.get("lua")
        if lua_block:
            for ns in lua_block.get("namespaces", []):
                nsp = str(ns.get("path", ""))
                prefix = "ark" if nsp == "" else f"ark.{nsp}"
                for fn in ns.get("functions", []):
                    ceq = fn.get("c_equiv")
                    if ceq and ceq not in c_methods_index:
                        errors.append(f"{dom}: {prefix}.{fn['name']} has dangling c_equiv '{ceq}'")

    return errors


# -----------------------------------------------------------------------------
# Generator 1: Pure C11 Public ABI Headers (`sdk/c_api/*.h`)
# -----------------------------------------------------------------------------

def _format_c_doc(doc: str, indent: str = "") -> List[str]:
    if not doc:
        return []
    raw_lines = doc.rstrip("\n").split("\n")
    out = [f"{indent}/**"]
    for ln in raw_lines:
        out.append(f"{indent} * {ln}" if ln else f"{indent} *")
    out.append(f"{indent} */")
    return out


def render_c_header(mod: Dict[str, Any]) -> str:
    c_api = mod["c_api"]
    dom = mod["domain"]
    guard = c_api["guard"]
    includes = c_api.get("includes", ["stdbool.h", "stddef.h", "stdint.h"])

    lines: List[str] = [
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        f"/* AUTO-GENERATED from sdk/idl/{dom}.yaml via tools/sdk_idl.py (M8.6). */",
        "/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */",
        "",
    ]
    for inc in includes:
        lines.append(f"#include <{inc}>")
    local_includes = c_api.get("local_includes", [])
    if local_includes:
        lines.append("")
        for linc in local_includes:
            lines.append(f'#include "{linc}"')
    lines.extend([
        "",
        "#ifdef __cplusplus",
        'extern "C" {',
        "#endif",
        "",
    ])

    if c_api.get("doc"):
        lines.extend(_format_c_doc(c_api["doc"]))
        lines.append("")

    decls = c_api.get("declarations", [])
    prev_kind: Optional[str] = None
    for decl in decls:
        kind = decl["kind"]
        if prev_kind is not None and (prev_kind != kind or kind in ("enum", "struct", "api_table")):
            if lines and lines[-1] != "":
                lines.append("")

        if decl.get("doc"):
            lines.extend(_format_c_doc(decl["doc"]))

        if kind == "macro":
            name = decl["name"]
            val = decl["value"]
            if "params" in decl:
                lines.append(f"#define {name}({decl['params']}) {val}")
            else:
                lines.append(f"#define {name} {val}")
        elif kind == "opaque":
            name = decl["name"]
            lines.append(f"typedef struct {name} {name};")
        elif kind == "alias":
            lines.append(f"typedef {decl['target']} {decl['name']};")
        elif kind == "enum":
            ename = decl["name"]
            lines.append(f"typedef enum {ename} {{")
            vals = decl.get("values", [])
            for idx, v in enumerate(vals):
                comma = "," if idx + 1 < len(vals) else ""
                if "value" in v and v["value"] is not None:
                    lines.append(f"    {v['name']} = {v['value']}{comma}")
                else:
                    lines.append(f"    {v['name']}{comma}")
            lines.append(f"}} {ename};")
        elif kind == "callback":
            lines.append(f"typedef {decl['return_type']} (*{decl['name']})({decl['params']});")
        elif kind == "struct":
            sname = decl["name"]
            lines.append(f"typedef struct {sname} {{")
            for f in decl.get("fields", []):
                if f.get("kind") == "fnptr":
                    lines.append(f"    {f['return_type']} (*{f['name']})({f['params']});")
                else:
                    arr = f"[{f['array']}]" if f.get("array") else ""
                    lines.append(f"    {f['type']} {f['name']}{arr};")
            lines.append(f"}} {sname};")
        elif kind == "api_table":
            tname = decl["name"]
            lines.append(f"typedef struct {tname} {{")
            lines.append("    uint32_t api_version;")
            lines.append("    uint32_t struct_size;")
            lines.append("")
            for m in decl.get("methods", []):
                lines.append(f"    {m['return_type']} (*{m['name']})({m['params']});")
            lines.append(f"}} {tname};")
        else:
            raise ValueError(f"Unknown C declaration kind: {kind}")

        prev_kind = kind

    lines.extend([
        "",
        "#ifdef __cplusplus",
        "}",
        "#endif",
        "",
        f"#endif /* {guard} */",
        "",
    ])
    return "\n".join(lines)


# -----------------------------------------------------------------------------
# Generator 2 & 3: LuaLS Meta Stubs & Unified Markdown API Reference
# -----------------------------------------------------------------------------

def _idl_to_lua_meta(modules: List[Dict[str, Any]]) -> Tuple[Dict[str, gen_lua_api_docs.NamespaceMeta], List[Tuple[str, str]], Dict[str, str], Dict[str, str]]:
    namespaces: Dict[str, gen_lua_api_docs.NamespaceMeta] = {}
    root_constants: List[Tuple[str, str]] = []
    fn_stabilities: Dict[str, str] = {}
    fn_c_equiv: Dict[str, str] = {}

    for mod in modules:
        dom_stab = mod.get("stability", "stable")
        lua_block = mod.get("lua")
        if not lua_block:
            continue
        for rc in lua_block.get("root_constants", []):
            root_constants.append((rc["name"], rc["type"]))
        for ns in lua_block.get("namespaces", []):
            nsp = str(ns.get("path", ""))
            prefix = "ark" if nsp == "" else f"ark.{nsp}"
            ns_meta = gen_lua_api_docs.NamespaceMeta(
                path=nsp,
                since=str(ns.get("since", "0.1")),
                doc=str(ns.get("doc", "")),
                source_files=list(ns.get("source_files", [])),
            )
            for ef in ns.get("extra_fields", []):
                ns_meta.extra_fields.append((ef["name"], ef["type"], ef["doc"]))
            default_src = ns_meta.source_files[0] if ns_meta.source_files else ""
            for fn in ns.get("functions", []):
                fm = gen_lua_api_docs.FuncMeta(
                    name=fn["name"],
                    c_fn=fn["c_fn"],
                    capability=fn.get("capability", "ARK_CAP_NONE"),
                    tier=fn.get("tier", "standard"),
                    thread=fn.get("thread", "main_gl"),
                    signature=fn.get("signature"),
                    since=str(fn.get("since", "0.1")),
                    doc=fn.get("doc"),
                    auto_gate=bool(fn.get("auto_gate", False)),
                    source_file=fn.get("source_file", default_src),
                    stability=fn.get("stability", dom_stab),
                )
                ns_meta.functions.append(fm)
                full = f"{prefix}.{fn['name']}"
                fn_stabilities[full] = fn.get("stability", dom_stab)
                if fn.get("c_equiv"):
                    fn_c_equiv[full] = fn["c_equiv"]
            namespaces[nsp] = ns_meta

    return namespaces, root_constants, fn_stabilities, fn_c_equiv


def render_luals_meta_from_idl(modules: List[Dict[str, Any]]) -> str:
    namespaces, root_constants, fn_stabilities, _ = _idl_to_lua_meta(modules)
    lines: List[str] = [
        "---@meta",
        "-- AUTO-GENERATED by tools/sdk_idl.py from sdk/idl/*.yaml (M8.6 single-source SDK IDL).",
        "-- Do not edit manually; update sdk/idl/*.yaml and run `python tools/sdk_idl.py`.",
        "",
    ]
    children_of: Dict[str, List[str]] = {}
    for path in sorted(namespaces.keys(), key=gen_lua_api_docs._ns_sort_key):
        if path == "":
            continue
        parent = path.rsplit(".", 1)[0] if "." in path else ""
        children_of.setdefault(parent, []).append(path)

    lines.append("---@class ark")
    for cname, ctype in root_constants:
        lines.append(f"---@field {cname} {ctype}")
    for child in children_of.get("", []):
        lines.append(f"---@field {child} ark.{child}")
    lines.append("ark = {}")
    lines.append("")

    def emit_fn(owner: str, fn: gen_lua_api_docs.FuncMeta) -> None:
        full = f"{owner}.{fn.name}"
        stab = fn_stabilities.get(full, "stable")
        if fn.doc:
            lines.append(f"---{fn.doc}")
        meta_bits = [f"stability={stab}", f"tier={fn.tier}", f"thread={fn.thread}", f"since={fn.since}"]
        if fn.capability and fn.capability != "ARK_CAP_NONE":
            meta_bits.append(f"cap={fn.capability}")
        lines.append(f"---[{', '.join(meta_bits)}]")
        if stab == "deprecated":
            lines.append("---@deprecated")
        params, returns = gen_lua_api_docs._parse_sig_for_luals(fn.signature)
        for pname, ptype in params:
            lines.append(f"---@param {pname} {ptype}")
        for rtype in returns:
            lines.append(f"---@return {rtype}")
        lines.append(f"function {owner}.{fn.name}({gen_lua_api_docs._lua_param_names(params)}) end")
        lines.append("")

    root_ns = namespaces.get("")
    if root_ns:
        for fn in root_ns.functions:
            emit_fn("ark", fn)

    for path in sorted(namespaces.keys(), key=gen_lua_api_docs._ns_sort_key):
        if path == "":
            continue
        ns = namespaces[path]
        cls_name = f"ark.{path}"
        if ns.doc:
            lines.append(f"---{ns.doc} (since {ns.since})")
        lines.append(f"---@class {cls_name}")
        for ef_name, ef_type, ef_doc in ns.extra_fields:
            lines.append(f"---@field {ef_name} {ef_type} {ef_doc}")
        for child in children_of.get(path, []):
            leaf = child.rsplit(".", 1)[1]
            lines.append(f"---@field {leaf} ark.{child}")
        lines.append(f"{cls_name} = {{}}")
        lines.append("")
        for fn in ns.functions:
            emit_fn(cls_name, fn)

    return "\n".join(lines).rstrip() + "\n"


def c_api_table_metadata(header: Dict[str, Any], table: Dict[str, Any]) -> Tuple[Optional[str], Optional[str], str]:
    version = str(table.get("version", header.get("version", "1.0")))
    if header.get("is_core_header") and not table.get("api_name"):
        return None, None, version
    mod_id = str(table.get("mod_id", header.get("mod_id", "ark")))
    api_name = str(table.get("api_name", header.get("api_name", "")))
    return mod_id, api_name, version


def render_api_reference_from_idl(manifest: Dict[str, Any], modules: List[Dict[str, Any]]) -> str:
    namespaces, root_constants, fn_stabilities, fn_c_equiv = _idl_to_lua_meta(modules)
    sorted_paths = sorted(namespaces.keys(), key=gen_lua_api_docs._ns_sort_key)
    total_lua_fns = sum(len(namespaces[p].functions) for p in sorted_paths)

    c_tables: List[Tuple[str, str, str, str, int]] = []
    for mod in modules:
        c_api = mod.get("c_api")
        if not c_api:
            continue
        hdr = c_api["header"]
        for decl in c_api.get("declarations", []):
            if decl.get("kind") == "api_table":
                mod_id, api_name, version = c_api_table_metadata(c_api, decl)
                bus_id = f"{mod_id}:{api_name}" if api_name is not None else "core"
                c_tables.append((decl["name"], hdr, bus_id, version, len(decl.get("methods", []))))
    total_c_fns = sum(t[4] for t in c_tables)

    stab_counts = {"stable": 0, "experimental": 0, "deprecated": 0}
    for stab_v in fn_stabilities.values():
        stab_counts[stab_v] = stab_counts.get(stab_v, 0) + 1

    lines: List[str] = [
        "# ArkModLoader Dual SDK API Reference (Lua + C-ABI)",
        "",
        "> **Auto-generated** from the single-source contract IDL (`sdk/idl/*.yaml`) via `python tools/sdk_idl.py` (M8.6).",
        "> Runtime reflection is also available directly inside Lua via `ark.registry.api_metadata([namespace], [stability])`.",
        "> For Lua ↔ C-ABI parity coverage, see [`docs/SDK_PARITY_REPORT.md`](SDK_PARITY_REPORT.md); for Lua stability guarantees, see [`ADR-003`](adr/ADR-003-lua-api-stability-policy.md).",
        "",
        f"- **C-ABI Version**: `v{manifest.get('c_abi_version', '1.0')}` ({'frozen' if manifest.get('c_abi_frozen') else 'pre-1.0'}) — `{len(c_tables)}` versioned tables, `{total_c_fns}` C functions",
        f"- **Lua SDK**: `{len(sorted_paths)}` namespaces (including root `ark`), `{total_lua_fns}` functions (`{stab_counts['stable']}` stable / `{stab_counts['experimental']}` experimental / `{stab_counts['deprecated']}` deprecated), `{len(root_constants)}` root constants",
        "",
        "## C-ABI Tables (`sdk/c_api/`)",
        "",
        "| Table | Header | ModBus ID | Version | Methods |",
        "|---|---|---|---|---:|",
    ]
    for tname, hdr, bus_id, ver, count in c_tables:
        lines.append(f"| `{tname}` | [`{hdr}`](../sdk/c_api/{hdr}) | `{bus_id}` | `{ver}` | {count} |")

    all_events, _, _, _ = sdk_runtime_codegen.collect_and_validate_events(modules)
    if all_events:
        lines.extend([
            "",
            "## Domain Event Catalog (`sdk/idl/*.yaml`)",
            "",
            "| Event ID | Domain | Frequency | Thread | C++ Type | C ModBus Struct / Topic | Lua Hook |",
            "|---|---|---|---|---|---|---|",
        ])
        for ev in all_events:
            cpp_t = f"`{ev['cpp_type']}`" if ev.get("cpp_type") else "-"
            c_col = (
                f"`{ev['c_struct']}` (`{ev['modbus_topic']}`)"
                if ev.get("c_struct") and ev.get("modbus_topic")
                else "-"
            )
            lua_col = f"`{ev['lua_event']}`" if ev.get("lua_event") else "-"
            lines.append(
                f"| `{ev['id']}` | `{ev['domain']}` | `{ev['frequency']}` | `{ev['thread']}` | {cpp_t} | {c_col} | {lua_col} |"
            )

    lines.extend([
        "",
        "## Lua SDK Namespaces",
        "",
        "| Namespace | Functions | Since | Description |",
        "|---|---:|---|---|",
    ])
    for path in sorted_paths:
        ns = namespaces[path]
        display = "ark" if path == "" else f"ark.{path}"
        anchor = display.replace(".", "")
        desc = ns.doc.replace("|", "\\|") if ns.doc else ""
        lines.append(f"| [`{display}`](#{anchor}) | {len(ns.functions)} | `{ns.since}` | {desc} |")
    lines.append("")

    if root_constants:
        lines.extend([
            "## Root Constants",
            "",
            "| Constant | Type |",
            "|---|---|",
        ])
        for cname, ctype in root_constants:
            lines.append(f"| `ark.{cname}` | `{ctype}` |")
        lines.append("")

    for path in sorted_paths:
        ns = namespaces[path]
        display = "ark" if path == "" else f"ark.{path}"
        lines.append(f"## `{display}`")
        lines.append("")
        if ns.doc:
            lines.append(f"{ns.doc} *(since `{ns.since}`)*")
            lines.append("")
        if ns.extra_fields:
            lines.append("**Fields**:")
            lines.append("")
            for ef_name, ef_type, ef_doc in ns.extra_fields:
                lines.append(f"- `{display}.{ef_name}` (`{ef_type}`): {ef_doc}")
            lines.append("")
        lines.append("| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |")
        lines.append("|---|---|---|---|---|---|---|---|")
        for fn in ns.functions:
            full = f"{display}.{fn.name}"
            stab = fn_stabilities.get(full, "stable")
            cap_str = "-" if fn.capability == "ARK_CAP_NONE" else f"`{fn.capability}`"
            ceq = f"`{fn_c_equiv[full]}`" if full in fn_c_equiv else "-"
            note_parts: List[str] = []
            if fn.signature:
                signature = fn.signature.replace("|", "\\|")
                note_parts.append(f"`{signature}`")
            if fn.doc:
                note_parts.append(fn.doc.replace("|", "\\|"))
            notes = " — ".join(note_parts)
            lines.append(
                f"| `{full}` | `{stab}` | `{fn.tier}` | {cap_str} | `{fn.thread}` | `{fn.since}` | {ceq} | {notes} |"
            )
        lines.append("")

    return "\n".join(lines).rstrip() + "\n"


# -----------------------------------------------------------------------------
# Generator 4: Lua <-> C-ABI Parity Report (`docs/SDK_PARITY_REPORT.md`)
# -----------------------------------------------------------------------------

def render_parity_report(manifest: Dict[str, Any], modules: List[Dict[str, Any]]) -> str:
    total_c = 0
    matched_c = 0
    total_lua = 0
    matched_lua = 0
    domain_rows: List[Tuple[str, str, int, int, int, int]] = []
    detail_sections: List[str] = []

    for mod in modules:
        dom = mod["domain"]
        c_api = mod.get("c_api")
        lua_block = mod.get("lua")

        c_table_name = "-"
        c_methods: List[Tuple[str, Optional[str]]] = []
        if c_api:
            for decl in c_api.get("declarations", []):
                if decl.get("kind") == "api_table":
                    c_table_name = decl["name"]
                    for m in decl.get("methods", []):
                        c_methods.append((m["name"], m.get("lua_equiv")))

        lua_fns: List[Tuple[str, Optional[str]]] = []
        if lua_block:
            for ns in lua_block.get("namespaces", []):
                nsp = str(ns.get("path", ""))
                prefix = "ark" if nsp == "" else f"ark.{nsp}"
                for fn in ns.get("functions", []):
                    lua_fns.append((f"{prefix}.{fn['name']}", fn.get("c_equiv")))

        dom_c = len(c_methods)
        dom_c_matched = sum(1 for _, leq in c_methods if leq)
        dom_lua = len(lua_fns)
        dom_lua_matched = sum(1 for _, ceq in lua_fns if ceq)

        total_c += dom_c
        matched_c += dom_c_matched
        total_lua += dom_lua
        matched_lua += dom_lua_matched
        domain_rows.append((dom, c_table_name, dom_c, dom_c_matched, dom_lua, dom_lua_matched))

        sec: List[str] = [f"### Domain: `{dom}` — {mod.get('summary', '')}", ""]
        if c_methods:
            c_only = [m for m, leq in c_methods if not leq]
            sec.append(f"- **C-ABI Table**: `{c_table_name}` ({dom_c_matched}/{dom_c} methods mapped to Lua)")
            if c_only:
                sec.append(f"  - Native/C-only ({len(c_only)}): " + ", ".join(f"`{m}`" for m in c_only))
        else:
            sec.append("- **C-ABI Table**: *(Lua-primary kernel services — no C-ABI ModBus table yet)*")
        if lua_fns:
            sec.append(f"- **Lua Functions**: {dom_lua_matched}/{dom_lua} mapped directly to C-ABI methods")
        sec.append("")
        detail_sections.extend(sec)

    c_pct = (100.0 * matched_c / total_c) if total_c else 0.0
    lua_pct = (100.0 * matched_lua / total_lua) if total_lua else 0.0

    lines: List[str] = [
        "# ArkModLoader Dual SDK Parity Report (Lua ↔ C-ABI)",
        "",
        "> **Auto-generated** from `sdk/idl/*.yaml` via `python tools/sdk_idl.py` (M8.6).",
        "> Every `lua_equiv` and `c_equiv` link below is statically verified in Tier-1 CI — zero dangling references allowed.",
        "",
        "## Summary",
        "",
        f"- **C-ABI Contract Version**: `v{manifest.get('c_abi_version', '1.0')}` ({'FROZEN' if manifest.get('c_abi_frozen') else 'pre-1.0'})",
        f"- **Total C-ABI Table Methods**: `{total_c}` (`{matched_c}` mapped to Lua = **{c_pct:.1f}%**; `{total_c - matched_c}` native-only ABI/hook/binary-event primitives)",
        f"- **Total Lua SDK Functions**: `{total_lua}` (`{matched_lua}` mapped directly to C-ABI = **{lua_pct:.1f}%**; `{total_lua - matched_lua}` Lua-only ergonomics & kernel services)",
        "",
        "## Per-Domain Parity Matrix",
        "",
        "| Domain | C-ABI Table | C Methods | C→Lua Mapped | Lua Functions | Lua→C Mapped |",
        "|---|---|---:|---:|---:|---:|",
    ]
    for dom, tname, dc, dcm, dl, dlm in domain_rows:
        tdisp = f"`{tname}`" if tname != "-" else "-"
        lines.append(f"| [`{dom}`](../sdk/idl/{dom}.yaml) | {tdisp} | {dc} | {dcm} | {dl} | {dlm} |")
    lines.extend(["", "## Domain Breakdown", ""])
    lines.extend(detail_sections)
    return "\n".join(lines).rstrip() + "\n"


# -----------------------------------------------------------------------------
# Generator 5: C++ `LuaFunctionSpec` Skeleton Emitter (`--emit-lua-skeleton`)
# -----------------------------------------------------------------------------

def render_lua_skeleton(modules: List[Dict[str, Any]], target: str) -> Optional[str]:
    selected: List[Tuple[str, Dict[str, Any]]] = []
    for mod in modules:
        dom = mod["domain"]
        lua_block = mod.get("lua")
        if not lua_block:
            continue
        for ns in lua_block.get("namespaces", []):
            nsp = str(ns.get("path", ""))
            if target in (dom, nsp, f"ark.{nsp}" if nsp else "ark"):
                selected.append((dom, ns))
    if not selected:
        return None

    lines: List[str] = [
        f"// AUTO-GENERATED LuaFunctionSpec skeleton from sdk/idl/ for target '{target}'",
        "// Include inside the owning module's `*_lua_bind.cpp` after defining each `l_*` callback.",
        '#include "host/lua_binding_registrar.hpp"',
        "",
        "namespace ark::runtime {",
        "",
    ]
    for dom, ns in selected:
        nsp = str(ns.get("path", ""))
        ident = re.sub(r"[^A-Za-z0-9_]", "_", nsp) if nsp else "root"
        lines.append(f"// Domain: {dom} | Namespace: {'ark' if not nsp else 'ark.' + nsp}")
        lines.append(f"static constexpr LuaFunctionSpec k_{ident}_specs[] = {{")
        for fn in ns.get("functions", []):
            cap = fn.get("capability", "ARK_CAP_NONE")
            tier = TIER_TO_CPP[fn.get("tier", "standard")]
            thread = THREAD_TO_CPP[fn.get("thread", "main_gl")]
            sig = f'"{fn["signature"]}"' if fn.get("signature") else "nullptr"
            since = f'"{fn.get("since", "0.1")}"'
            doc_raw = fn.get("doc")
            doc = '"' + doc_raw.replace("\\", "\\\\").replace('"', '\\"') + '"' if doc_raw else "nullptr"
            ag = "true" if fn.get("auto_gate") else "false"
            stab_cpp = STABILITY_TO_CPP[fn.get("stability", "stable")]
            lines.append(
                f'    {{"{fn["name"]}", {fn["c_fn"]}, {cap}, {tier}, {thread}, {sig}, {since}, {doc}, {ag}, {stab_cpp}}},'
            )
        lines.append("};")
        ns_doc_raw = ns.get("doc", "")
        ns_doc = '"' + ns_doc_raw.replace("\\", "\\\\").replace('"', '\\"') + '"' if ns_doc_raw else "nullptr"
        lines.append(f"inline void register_{ident}_idl_contract(ILuaBindingRegistrar& reg) {{")
        lines.append(
            f'    reg.register_namespace({{"{nsp}", k_{ident}_specs, std::size(k_{ident}_specs), "{ns.get("since", "0.1")}", {ns_doc}}});'
        )
        lines.append("}")
        lines.append("")
    lines.append("} // namespace ark::runtime")
    return "\n".join(lines) + "\n"


# -----------------------------------------------------------------------------
# Audit: 1:1 Contract Parity Between `sdk/idl/*.yaml` and C++ `LuaFunctionSpec`
# -----------------------------------------------------------------------------

def audit_lua_cpp_parity(modules: List[Dict[str, Any]], generated: Dict[pathlib.Path, str]) -> List[str]:
    """Verify runtime and extension Lua contracts against sdk/idl/*.yaml."""
    errors: List[str] = []
    idl_ns, idl_consts, _, _ = _idl_to_lua_meta(modules)
    cpp_ns, cpp_consts = gen_lua_api_docs.parse_bindings(generated)

    if set(idl_ns.keys()) != set(cpp_ns.keys()):
        missing_in_idl = sorted(set(cpp_ns.keys()) - set(idl_ns.keys()))
        extra_in_idl = sorted(set(idl_ns.keys()) - set(cpp_ns.keys()))
        if missing_in_idl:
            errors.append(f"Lua namespaces in C++ missing from sdk/idl/: {missing_in_idl}")
        if extra_in_idl:
            errors.append(f"Lua namespaces in sdk/idl/ missing from C++: {extra_in_idl}")

    if idl_consts != cpp_consts:
        errors.append(f"Root Lua constants mismatch: idl={len(idl_consts)} vs cpp={len(cpp_consts)}")

    for nsp in sorted(set(idl_ns.keys()) & set(cpp_ns.keys())):
        ins = idl_ns[nsp]
        cns = cpp_ns[nsp]
        prefix = "ark" if nsp == "" else f"ark.{nsp}"
        if ins.since != cns.since or ins.doc != cns.doc:
            errors.append(f"Namespace {prefix}: metadata drift between sdk/idl/ and C++")
        imap = {f.name: f for f in ins.functions}
        cmap = {f.name: f for f in cns.functions}
        if set(imap.keys()) != set(cmap.keys()):
            missing = sorted(set(cmap.keys()) - set(imap.keys()))
            extra = sorted(set(imap.keys()) - set(cmap.keys()))
            if missing:
                errors.append(f"{prefix}: C++ functions missing from sdk/idl/: {missing[:8]}")
            if extra:
                errors.append(f"{prefix}: sdk/idl/ functions missing from C++: {extra[:8]}")
            continue
        for fname in sorted(imap.keys()):
            ifn = imap[fname]
            cfn = cmap[fname]
            diffs: List[str] = []
            for attr in ("c_fn", "capability", "tier", "thread", "stability", "signature", "since", "doc", "auto_gate"):
                if getattr(ifn, attr) != getattr(cfn, attr):
                    diffs.append(f"{attr}: idl={getattr(ifn, attr)!r} vs cpp={getattr(cfn, attr)!r}")
            if diffs:
                errors.append(f"{prefix}.{fname}: contract drift ({'; '.join(diffs)})")
    return errors


# -----------------------------------------------------------------------------
# Main Generate / Check / Self-Test Entrypoints
# -----------------------------------------------------------------------------

def run_generate_or_check(check_only: bool) -> int:
    manifest, modules, load_errs = load_idl(IDL_DIR, verify_pyyaml=check_only)
    if load_errs:
        for e in load_errs:
            print(f"[FAIL] {e}", file=sys.stderr)
        return 1

    val_errs = validate_idl(manifest, modules)
    if val_errs:
        for e in val_errs:
            print(f"[FAIL] IDL validation: {e}", file=sys.stderr)
        return 1

    runtime_outputs, runtime_errs = sdk_runtime_codegen.render_runtime(modules, ROOT)
    if runtime_errs:
        for e in runtime_errs:
            print(f"[FAIL] Runtime bindings: {e}", file=sys.stderr)
        return 1

    cpp_errs = audit_lua_cpp_parity(modules, runtime_outputs)
    if cpp_errs:
        for e in cpp_errs:
            print(f"[FAIL] Lua C++ <-> IDL parity: {e}", file=sys.stderr)
        return 1

    # Build all expected generated outputs
    expected_files = [(ROOT / path, contents) for path, contents in sorted(runtime_outputs.items())]
    try:
        expected_files.extend((ROOT / path, contents) for path, contents in sdk_wasm_codegen.render(modules).items())
    except (ValueError, KeyError, TypeError) as exc:
        print(f"[FAIL] Wasm IDL: {exc}", file=sys.stderr)
        return 1
    c_header_count = 0
    for mod in modules:
        if mod.get("c_api"):
            hdr_name = mod["c_api"]["header"]
            expected_files.append((C_API_DIR / hdr_name, render_c_header(mod)))
            c_header_count += 1

    expected_files.append((OUT_META, render_luals_meta_from_idl(modules)))
    expected_files.append((OUT_API_MD, render_api_reference_from_idl(manifest, modules)))
    expected_files.append((OUT_PARITY_MD, render_parity_report(manifest, modules)))

    if check_only:
        drift = False
        for path, expected in expected_files:
            if not path.is_file():
                print(f"[FAIL] Missing generated file: {path.relative_to(ROOT).as_posix()}", file=sys.stderr)
                drift = True
                continue
            actual = path.read_bytes().decode("utf-8").replace("\r\n", "\n")
            if actual != expected:
                print(
                    f"[FAIL] Out-of-sync generated file: {path.relative_to(ROOT).as_posix()} "
                    "(run `python tools/sdk_idl.py`)",
                    file=sys.stderr,
                )
                drift = True
        if drift:
            return 1
        namespaces, _, _, _ = _idl_to_lua_meta(modules)
        total_lua = sum(len(ns.functions) for ns in namespaces.values())
        print(
            f"[PASS] Single SDK IDL in sync: {len(modules)} domains, {c_header_count} C-ABI headers "
            f"(v{manifest.get('c_abi_version')}), {len(namespaces)} Lua namespaces ({total_lua} functions), "
            "runtime Lua and ModBus code, LuaLS stubs, API reference & parity report verified"
        )
        return 0

    changed = 0
    for path, content in expected_files:
        if path.is_file() and path.read_text(encoding="utf-8") == content:
            continue
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content.encode("utf-8"))
        changed += 1
        print(f"[GEN] {path.relative_to(ROOT).as_posix()} ({len(content)} B)")
    print(f"[DONE] Updated {changed} of {len(expected_files)} generated files from {len(modules)} IDL domains.")
    return 0


def run_self_test() -> int:
    # 1. mini_yaml self-test
    assert mini_yaml._self_test() == 0

    # 2. Load real IDL and verify positive validation
    manifest, modules, load_errs = load_idl(IDL_DIR, verify_pyyaml=True)
    assert not load_errs, f"IDL load errors: {load_errs}"
    assert not validate_idl(manifest, modules), "Valid IDL must pass validation"

    # 3. Verify every generated C header passes check_c_abi.parse_header with 0 hygiene errors
    for mod in modules:
        if not mod.get("c_api"):
            continue
        hdr_name = mod["c_api"]["header"]
        rendered = render_c_header(mod)
        _, errs = check_c_abi.parse_header(hdr_name, rendered)
        assert not errs, f"Generated {hdr_name} failed C-ABI hygiene: {errs}"

    # 4. Verify LuaFunctionSpec skeleton emission works
    skel = render_lua_skeleton(modules, "replay")
    assert skel is not None and "LuaFunctionSpec k_replay_specs[]" in skel and "lua_replay_is_ready" in skel

    # 5. Negative test: dangling lua_equiv must be caught
    bad_mods = copy.deepcopy(modules)
    for m in bad_mods:
        if m["domain"] == "replay":
            for decl in m["c_api"]["declarations"]:
                if decl["kind"] == "api_table":
                    decl["methods"][0]["lua_equiv"] = "ark.replay.nonexistent_fn"
                    break
    assert validate_idl(manifest, bad_mods), "Dangling lua_equiv must fail validation"

    # 6. Negative test: invalid stability tier must be caught
    bad_stab = copy.deepcopy(modules)
    bad_stab[0]["lua"]["namespaces"][0]["functions"][0]["stability"] = "bogus_tier"
    assert validate_idl(manifest, bad_stab), "Invalid stability tier must fail validation"

    # Verify the runtime generator preserves pre-lookup validation, optional
    # multi-return values, and required C table entries.
    outputs, errors = sdk_runtime_codegen.render_runtime(modules, ROOT)
    assert not errors and outputs, errors
    wrapper = "\n".join(sdk_runtime_codegen.lua_wrapper("lua_sample", {
        "service": "SampleService", "method": "position", "args": [["handle", 1], ["float", 2, 0.5]],
        "before_service": 1, "result": "optional_tuple", "fields": ["x", "y"],
    }))
    assert wrapper.index("luaL_checkinteger") < wrapper.index("!service") < wrapper.index("luaL_optnumber")
    assert "lua_pushnil(L);" in wrapper and "value->x" in wrapper and "return 2;" in wrapper
    wrapper = "\n".join(sdk_runtime_codegen.lua_wrapper("lua_guarded", {
        "service": "SampleService", "method": "change", "host_guard": "allow_change",
        "args": [["checked_i32", 1], ["bool", 2]], "before_service": 2, "result": "bool",
    }))
    assert wrapper.index("!allow_change") < wrapper.index("luaL_checkinteger") < wrapper.index("!service")
    assert wrapper.index("std::in_range<int32_t>") < wrapper.index("static_cast<int32_t>")
    wrapper = "\n".join(sdk_runtime_codegen.lua_wrapper("lua_sample", {
        "service": "SampleService", "method": "lookup", "result": "optional_string", "missing_arg": 2,
    }))
    assert wrapper.count("lua_pushvalue(L, 2)") == 2
    broken_runtime = copy.deepcopy(modules)
    c_api = next(mod["c_api"] for mod in broken_runtime if mod["domain"] == "gameplay")
    table = next(decl for decl in c_api["declarations"] if decl["kind"] == "api_table")
    table["runtime_export"] = "UNKNOWN_API"
    _, errors = sdk_runtime_codegen.render_runtime(broken_runtime, ROOT)
    assert errors, "Unknown runtime ModBus macros must fail validation"

    # M10.5: negative event contract tests
    bad_event_freq = copy.deepcopy(modules)
    bad_event_freq[0]["events"][0]["frequency"] = "ultra_bogus"
    _, errors = sdk_runtime_codegen.render_runtime(bad_event_freq, ROOT)
    assert errors, "Invalid event frequency must fail validation"

    bad_event_struct = copy.deepcopy(modules)
    gp_mod = next(mod for mod in bad_event_struct if mod["domain"] == "gameplay")
    gp_mod["events"][0]["c_struct"] = "ArkNonExistentEvent"
    _, errors = sdk_runtime_codegen.render_runtime(bad_event_struct, ROOT)
    assert errors, "Undeclared event c_struct must fail validation"

    # TypedEventBus::kFastSlotCapacity overflow guard negative test
    fast_cap = sdk_runtime_codegen.read_fast_slot_capacity(ROOT)
    overflow_mods = copy.deepcopy(modules)
    overflow_mods[0].setdefault("events", [])
    for idx in range(fast_cap + 1):
        overflow_mods[0]["events"].append({
            "id": f"synthetic_overflow_{idx}",
            "frequency": "lifecycle",
            "thread": "any",
            "cpp_type": f"SyntheticOverflowEvent{idx}",
        })
    _, _, _, cap_errors = sdk_runtime_codegen.collect_and_validate_events(
        overflow_mods, fast_slot_capacity=fast_cap
    )
    assert any("kFastSlotCapacity" in e for e in cap_errors), (
        f"Exceeding kFastSlotCapacity ({fast_cap}) must fail validation, got {cap_errors}"
    )

    # ADR-005: negative test — appending any 19th method to frozen ArkHostAPI v2.0 must fail validation
    bad_host_growth = copy.deepcopy(modules)
    core_mod = next(mod for mod in bad_host_growth if mod["domain"] == "core")
    host_tbl = next(d for d in core_mod["c_api"]["declarations"] if d.get("name") == "ArkHostAPI")
    host_tbl["methods"].append({"name": "forbidden_19th_method", "return_type": "bool", "params": "void"})
    assert validate_idl(manifest, bad_host_growth), "ADR-005: growing frozen ArkHostAPI v2.0 must fail validation"

    # M11.3: mini_yaml compact nested sequence & quoted mapping key parity tests
    nested_yaml = (
        "items:\n"
        "  - - move\n"
        "    - - table_struct\n"
        "      - 1\n"
        "      - DemoStruct\n"
        "      - - [string, id, id]\n"
        "        - - enum_str\n"
        "          - mode\n"
        "          - mode\n"
        "          - \"cpp:DemoMode::Fast\": fast\n"
        "            \"cpp:DemoMode::Slow\": slow\n"
        "          - normal\n"
    )
    parsed_nested = mini_yaml.load_yaml(nested_yaml)
    assert parsed_nested["items"][0][0] == "move"
    assert parsed_nested["items"][0][1][0] == "table_struct"
    assert parsed_nested["items"][0][1][3][1][3] == {"cpp:DemoMode::Fast": "fast", "cpp:DemoMode::Slow": "slow"}

    # M11.3: kernel codec & enriched wrapper positive + negative tests
    k_enc = "\n".join(sdk_runtime_codegen.render_kernel_encoder({
        "name": "encode_demo",
        "cpp_type": "DemoInfo",
        "fields": [
            ["enum_str", "kind", "kind", {"cpp:DemoKind::Fast": "fast"}, "normal"],
            ["cond_field", "tag", "has_tag", "integer", "tag"],
            ["sum_size", "total", "a", "b"],
            ["opt_encoder", "sub", "encode_sub", "sub"],
            ["inline_array", "pts", "pts", [["number", "x", "x"], ["number", "y", "y"]]],
        ],
    }))
    assert "DemoKind::Fast" in k_enc and "value.a.size() + value.b.size()" in k_enc and "encode_sub(L, *value.sub)" in k_enc
    k_dec = "\n".join(sdk_runtime_codegen.render_kernel_decoder({
        "name": "decode_demo",
        "cpp_type": "DemoReq",
        "pass_owner": True,
        "fields": [
            ["string_alias", ["id", "key"], "id"],
            ["color3_opt", "color", "color"],
            ["opt_i32", "ms", "ms"],
        ],
    }))
    assert "out.owner_mod_id = owner_mod_id;" in k_dec and "Color3u8" in k_dec
    assert "integer_field<int32_t>" in k_dec and "out.ms =" in k_dec

    w_cap = "\n".join(sdk_runtime_codegen.lua_wrapper("lua_demo_cap", {
        "service": "DemoService", "method": "run",
        "args": [["mod_id"], ["pos_u64", 1], ["build_struct", "DemoCfg", [["arg_cstr", 2, "name"]]]],
        "read_order": [2, 3, 1], "before_service": 2,
        "capability_guard": ["ARK_CAP_LOCAL_IPC", "denied", "bool"],
        "missing": False, "result": "bool_error_opt",
    }))
    assert "ARK_CAP_LOCAL_IPC" in w_cap and "if (!ok && !error.empty())" in w_cap and "lua_pushboolean(L, false);" in w_cap

    w_opt_i32 = "\n".join(sdk_runtime_codegen.lua_wrapper("lua_demo_depth", {
        "service": "DemoService", "method": "depth",
        "args": [["checked_i32", 1]], "before_service": 1, "result": "optional_number",
    }))
    assert "std::in_range<int32_t>" in w_opt_i32 and "lua_pushnil(L);" in w_opt_i32

    try:
        sdk_runtime_codegen.lua_wrapper("lua_bad_checked", {
            "service": "DemoService", "method": "depth",
            "args": [["checked_i32", 1]], "result": "integer",
        })
        raise AssertionError("checked_i32 with integer result must fail")
    except ValueError:
        pass
    try:
        sdk_runtime_codegen.lua_wrapper("lua_bad_fail_error", {
            "service": "DemoService", "method": "run",
            "fail_error": "oops", "result": "integer",
        })
        raise AssertionError("fail_error with non-bool result must fail")
    except ValueError:
        pass

    # M11.3: standalone C-ABI extension bridge codegen positive + negative tests
    import sdk_extension_codegen  # noqa: E402

    ext_bridge = {"lua_expr": "ext->lua_bridge()", "ctx_expr": "ext->ctx()", "ext_expr": "active_extension()", "state_type": "DemoState"}
    ext_w = "\n".join(sdk_extension_codegen.render_ext_wrapper(
        "lua_ext_demo",
        {
            "method": "set_pose",
            "args": [
                ["mod_id_str"],
                ["table_struct", 1, "DemoPose", [["raw_float", "rot_x", "rot_x", 0.0], ["string", "id", "id"]]],
                ["retained_callback", 2],
            ],
            "result": "bool_error_opt",
        },
        ext_bridge,
    ))
    assert (
        "idl_bridge::field_raw_float" in ext_w
        and "ArkHostLuaBridgeAPI" in ext_w
        and "lua_retain_callback" in ext_w
        and "lua_State" not in ext_w
    )
    for ext_name in ("live_art", "world", "partners", "story", "modes", "replay"):
        gen_key = pathlib.Path(f"extensions/{ext_name}/generated/idl_{ext_name}_lua_bridge.generated.hpp")
        assert gen_key in outputs, f"Missing generated extension bridge {gen_key}"
        assert "#include" not in outputs[gen_key] and "lua_State" not in outputs[gen_key]
    try:
        sdk_extension_codegen.render_ext_wrapper(
            "lua_ext_bad",
            {"method": "run", "args": [["bogus_kind", 0]], "result": "bool"},
            ext_bridge,
        )
        raise AssertionError("Unknown extension arg kind must fail")
    except ValueError:
        pass

    print("SDK IDL self-test: PASS")
    return 0


def report_runtime_coverage(modules: List[Dict[str, Any]]) -> None:
    kernel_all: Set[Tuple[str, str]] = set()
    kernel_gen: Set[Tuple[str, str]] = set()
    ext_all: Set[Tuple[str, str]] = set()
    ext_gen: Set[Tuple[str, str]] = set()
    sources_seen: Set[str] = set()
    for mod in modules:
        for ns in mod.get("lua", {}).get("namespaces", []):
            sources = ns.get("source_files", [])
            default_source = sources[0] if sources else ""
            for fn in ns.get("functions", []):
                source = fn.get("source_file", default_source)
                sources_seen.add(source)
                callback = (source, fn["c_fn"])
                is_gen = bool(ns.get("registrations")) and "bind" in fn
                if source.startswith("runtime/"):
                    kernel_all.add(callback)
                    if is_gen:
                        kernel_gen.add(callback)
                elif source.startswith("extensions/"):
                    ext_all.add(callback)
                    if is_gen:
                        ext_gen.add(callback)
    k_tot, k_cnt = len(kernel_all), len(kernel_gen)
    e_tot, e_cnt = len(ext_all), len(ext_gen)
    all_tot, all_cnt = k_tot + e_tot, k_cnt + e_cnt
    k_pct = 100 * k_cnt / k_tot if k_tot else 0.0
    e_pct = 100 * e_cnt / e_tot if e_tot else 0.0
    all_pct = 100 * all_cnt / all_tot if all_tot else 0.0
    hand_lines = sum(
        len((ROOT / src).read_text(encoding="utf-8").splitlines())
        for src in sorted(sources_seen)
        if (ROOT / src).is_file()
    )
    print(f"Kernel Lua callbacks generated from IDL:    {k_cnt}/{k_tot} ({k_pct:.2f}%)")
    print(f"Extension Lua callbacks generated from IDL: {e_cnt}/{e_tot} ({e_pct:.2f}%)")
    print(f"Combined Lua callbacks generated from IDL:  {all_cnt}/{all_tot} ({all_pct:.2f}%)")
    print(f"Hand-written Lua binding/bridge LOC:        {hand_lines} lines across {len(sources_seen)} files")


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="ArkModLoader Single-Source Contract SDK IDL Engine (M8.6)")
    ap.add_argument("--check", action="store_true", help="Verify all generated artifacts and C++ bindings match sdk/idl/")
    ap.add_argument("--bootstrap-idl", action="store_true", help="Extract sdk/idl/*.yaml from current C headers & Lua bindings")
    ap.add_argument("--no-freeze-v1", action="store_true", help="When bootstrapping, keep pre-1.0 version instead of v1.0")
    ap.add_argument("--emit-lua-skeleton", metavar="TARGET", help="Print C++ LuaFunctionSpec skeleton for a domain or Lua namespace")
    ap.add_argument("--report-runtime-coverage", action="store_true",
                    help="Report the share of unique kernel Lua callbacks generated from IDL recipes")
    ap.add_argument("--self-test", action="store_true", help="Run internal IDL parser, generator & validator self-tests")
    args = ap.parse_args(argv)

    if args.self_test:
        return run_self_test()
    if args.bootstrap_idl:
        return bootstrap_idl(freeze_v1=not args.no_freeze_v1)
    if args.emit_lua_skeleton or args.report_runtime_coverage:
        _, modules, errs = load_idl(IDL_DIR)
        if errs:
            for e in errs:
                print(f"[FAIL] {e}", file=sys.stderr)
            return 1
        if args.report_runtime_coverage:
            report_runtime_coverage(modules)
            return 0
        skel = render_lua_skeleton(modules, args.emit_lua_skeleton)
        if skel is None:
            print(f"[FAIL] Unknown domain or Lua namespace: {args.emit_lua_skeleton}", file=sys.stderr)
            return 1
        sys.stdout.write(skel)
        return 0
    return run_generate_or_check(check_only=args.check)


if __name__ == "__main__":
    raise SystemExit(main())
