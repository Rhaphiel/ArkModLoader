#!/usr/bin/env python3
"""
ArkModLoader Unified Offline Developer CLI (`ark`).

Consolidates project scaffolding, build-time Cocos2d-x `.plist + .png` sprite atlas
packing, signed `.amod` packaging & verification, Android APK / iOS IPA patching
(with `--auto-adapt`), cross-version profile migration, and loopback JSON-RPC / DAP
developer tooling into a single entry point.

Subcommands:
  ark new <mod_id> [--lua | --cpp | --wasm-cpp | --wasm-rust]
  ark build [--mod-dir PATH]          Build a freestanding Wasm guest
  ark pack [...]                      Pack & sign a Mod `.amod` with sprite atlas batching
  ark verify <path>                   Verify a `.amod` package (signature + atlases) or Mod dir
  ark patch-apk [...]                 Patch, auto-adapt & sign an Android APK (ark_patcher patch)
  ark patch-ipa [...]                 Patch, auto-adapt & emit AOT static bridge for an iOS IPA
  ark upgrade-profile [...]           Run cross-version profile analyze / auto-adapt / finalize
  ark dev [--watch MOD_DIR | dap | <rpc-cmd>] [...]   Sync Lua/Wasm/Web UI files, inspect a device, or attach VS Code DAP
  ark preview-web <mod_dir> [...]     Serve a Mod's WebView UI on 127.0.0.1 with mock window.arkWeb
  ark keygen [...]                    Generate Ed25519 `.amod` signing keypair
  ark atlas [pack | inspect] [...]    Standalone Cocos2d-x `.plist + .png` sprite atlas tool
"""

from __future__ import annotations

import argparse
import json
import re
import secrets
import sys
import tempfile
from pathlib import Path
from typing import Any, Dict, Optional, Sequence

TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = TOOLS_DIR.parent
for _extra_dir in (
    str(TOOLS_DIR),
    str(TOOLS_DIR / "patcher"),
    str(TOOLS_DIR / "ipc_client"),
):
    if _extra_dir not in sys.path:
        sys.path.insert(0, _extra_dir)

import amod_packager  # noqa: E402
import sprite_atlas  # noqa: E402
import validate_schemas  # noqa: E402
import wasm_project  # noqa: E402
import webview_dev_preview  # noqa: E402

MOD_ID_RE = re.compile(r"^[a-zA-Z0-9][a-zA-Z0-9._-]{1,95}$")

_TOP_LEVEL_HELP = """\
usage: ark [-h] [--self-test] <command> [args...]

ArkModLoader Unified Offline Developer CLI

commands:
  new               Scaffold a Lua, native C++, Wasm C++, or Wasm Rust Mod
  build             Compile a Wasm Mod
  pack              Pack & sign a Mod .amod with Cocos2d-x .plist+.png sprite atlas batching
  verify            Verify a signed .amod package (including atlases) or Mod directory
  patch-apk         Patch & sign an Android APK (supports --auto-adapt)
  patch-ipa         Patch a decrypted iOS IPA & inject AOT static bridge (supports --auto-adapt)
  upgrade-profile   Run cross-version binding relocation (analyze / auto-adapt / finalize / benchmark)
  dev               Loopback JSON-RPC developer CLI / Lua REPL (`ark dev dap` for VS Code DAP)
  preview-web       Preview a Mod's WebView frontend in a desktop browser with mock window.arkWeb
  keygen            Generate an Ed25519 signing keypair for .amod distribution
  atlas             Pack or inspect standalone Cocos2d-x .plist + .png spritesheets

Run `ark <command> --help` for command-specific options.
"""


def _slug_from_mod_id(mod_id: str) -> str:
    slug = re.sub(r"[^a-zA-Z0-9]+", "_", mod_id).strip("_").lower()
    if not slug or slug[0].isdigit():
        slug = "mod_" + slug
    return slug


def _make_ephemeral_dev_key() -> Dict[str, Any]:
    seed = secrets.token_bytes(32)
    pub = amod_packager.ed25519_public_key(seed)
    return {
        "algorithm": "ed25519",
        "key_id": "ark-ephemeral-dev",
        "publisher": "ark.local.dev",
        "seed": seed.hex(),
        "public_key": pub.hex(),
        "allow_native_code": False,
        "allow_binding_profiles": False,
    }


def scaffold_mod(
    mod_id: str,
    *,
    kind: str = "lua",
    out_dir: Optional[Path] = None,
    name: str = "",
    author: str = "ArkModAuthor",
    with_spritesheet: bool = False,
    force: bool = False,
) -> Path:
    """Create a starter Lua (Manifest v2) or C++20 (Manifest v3) Mod project directory."""
    if not MOD_ID_RE.fullmatch(mod_id):
        raise ValueError(
            f"Invalid mod id {mod_id!r}: must match {MOD_ID_RE.pattern} (2-96 chars, alnum/._-)"
        )
    if kind not in ("lua", "cpp", "wasm-cpp", "wasm-rust"):
        raise ValueError(f"Unsupported project kind {kind!r}")

    target_dir = (out_dir or Path.cwd()) / mod_id
    if target_dir.exists() and any(target_dir.iterdir()) and not force:
        raise FileExistsError(f"Target directory already exists and is non-empty: {target_dir} (use --force)")

    display_name = name.strip() or mod_id
    target_dir.mkdir(parents=True, exist_ok=True)

    if kind in ("wasm-cpp", "wasm-rust"):
        wasm_project.scaffold(target_dir, kind, mod_id, display_name, author, _slug_from_mod_id(mod_id))
        return target_dir

    if kind == "lua":
        manifest: Dict[str, Any] = {
            "manifest_version": 2,
            "id": mod_id,
            "name": display_name,
            "version": "0.1.0",
            "author": author,
            "description": f"Lua mod scaffolded by ark CLI ({mod_id}).",
            "loader_api": "^1.2.0",
            "type": "VIS",
            "sandbox": False,
            "entry_script": "main.lua",
            "asset_root": "assets",
            "permissions": ["hud_overlay"],
        }
        if with_spritesheet:
            manifest["spritesheets"] = {
                "ui": {
                    "sources": ["assets/sprites/*.png"],
                    "max_size": 2048,
                    "padding": 2,
                }
            }
            sprites_dir = target_dir / "assets" / "sprites"
            sprites_dir.mkdir(parents=True, exist_ok=True)
            (sprites_dir / "icon.png").write_bytes(
                sprite_atlas.make_solid_rgba_png(32, 32, (64, 192, 255, 255))
            )
        else:
            (target_dir / "assets").mkdir(parents=True, exist_ok=True)

        (target_dir / "mod.json").write_text(
            json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
        )
        lua_lines = [
            f"-- {display_name} ({mod_id})",
            f'ark.log("[{mod_id}] Mod loaded")',
            "",
            "ark.on_scene_enter(function(ev)",
            '    if ev and ev.scene_name then',
            f'        ark.log("[{mod_id}] Entered scene: " .. tostring(ev.scene_name))',
            "    end",
            "end)",
            "",
        ]
        if with_spritesheet:
            lua_lines.insert(
                2,
                f'-- Sprite frames are auto-namespaced under "{mod_id}/sprites/icon.png" when packed with `ark pack`.',
            )
        (target_dir / "main.lua").write_text("\n".join(lua_lines), encoding="utf-8")
        (target_dir / "README.md").write_text(
            f"# {display_name}\n\n"
            f"- **Mod ID**: `{mod_id}`\n"
            f"- **Type**: Lua (Manifest v2)\n\n"
            f"## Pack\n\n"
            f"```bash\n"
            f"ark pack --mod-dir . --key <your-key.priv.json> --out {mod_id}-0.1.0.amod\n"
            f"```\n",
            encoding="utf-8",
        )
        return target_dir

    # C++20 standalone C-ABI extension scaffold (Manifest v3, matches tests/fixtures/starter_cpp_mod)
    slug = _slug_from_mod_id(mod_id)
    target_name = f"ark_{slug}"
    so_name = f"lib{target_name}.so"
    manifest_cpp: Dict[str, Any] = {
        "manifest_version": 3,
        "id": mod_id,
        "name": display_name,
        "version": "0.1.0",
        "author": author,
        "description": f"C++20 standalone C-ABI mod scaffolded by ark CLI ({mod_id}).",
        "loader_api": "^1.2.0",
        "abi_min": "2.0",
        "entry_script": so_name,
    }
    (target_dir / "mod.json").write_text(
        json.dumps(manifest_cpp, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )
    (target_dir / "CMakeLists.txt").write_text(
        "cmake_minimum_required(VERSION 3.22)\n"
        f"project({target_name} LANGUAGES CXX)\n\n"
        'set(ARK_SDK_ROOT "" CACHE PATH "Directory containing ArkModLoader sdk/cpp and sdk/c_api")\n'
        'if (NOT EXISTS "${ARK_SDK_ROOT}/cpp/CMakeLists.txt" OR NOT EXISTS "${ARK_SDK_ROOT}/c_api/ark_api.h")\n'
        '    message(FATAL_ERROR "Set -DARK_SDK_ROOT=<path/to/ArkModLoader/sdk>")\n'
        "endif()\n"
        'add_subdirectory("${ARK_SDK_ROOT}/cpp" ark-sdk-cpp)\n\n'
        f"add_library({target_name} SHARED plugin.cpp)\n"
        f"target_link_libraries({target_name} PRIVATE ark_sdk_cpp)\n"
        f"set_target_properties({target_name} PROPERTIES\n"
        "    CXX_EXTENSIONS OFF\n"
        "    CXX_VISIBILITY_PRESET hidden\n"
        "    VISIBILITY_INLINES_HIDDEN YES\n"
        ")\n"
        "if (MSVC)\n"
        f"    target_compile_options({target_name} PRIVATE /W4 /permissive- /utf-8)\n"
        "else()\n"
        f"    target_compile_options({target_name} PRIVATE -Wall -Wextra -Wpedantic)\n"
        "endif()\n"
        "if (ANDROID)\n"
        f"    target_link_options({target_name} PRIVATE -Wl,-z,max-page-size=16384 -Wl,--exclude-libs,ALL)\n"
        "endif()\n",
        encoding="utf-8",
    )
    (target_dir / "plugin.cpp").write_text(
        '#include "ark_sdk.hpp"\n\n'
        "namespace {\n\n"
        "constexpr ArkModMetadata kMetadata{\n"
        f'    "{mod_id}", "{display_name}", "0.1.0", ARK_CAP_NONE, 0,\n'
        "};\n"
        "ark::sdk::HostClient sdk;\n"
        "ark::sdk::ScopedSceneEnterSub scene_subscription;\n\n"
        "void on_scene_enter(const ArkSceneEventInfo* event, void*) {\n"
        "    if (event && event->scene_name) {\n"
        "        sdk.log(ARK_LOG_INFO, kMetadata.id, event->scene_name);\n"
        "    }\n"
        "}\n\n"
        "} // namespace\n\n"
        "ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version() {\n"
        "    return ARK_API_VERSION_PACKED;\n"
        "}\n\n"
        "ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx, const ArkHostAPI* host,\n"
        "                                        const ArkModMetadata** metadata) {\n"
        "    if (!metadata || !sdk.bind(ctx, host)) return false;\n"
        "    scene_subscription = sdk.on_scene_enter(on_scene_enter, nullptr);\n"
        "    if (!scene_subscription) {\n"
        "        sdk.reset();\n"
        "        return false;\n"
        "    }\n"
        "    *metadata = &kMetadata;\n"
        '    sdk.log(ARK_LOG_INFO, kMetadata.id, "C++20 mod initialized");\n'
        "    return true;\n"
        "}\n\n"
        "ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown() {\n"
        "    scene_subscription.reset();\n"
        "    sdk.reset();\n"
        "}\n",
        encoding="utf-8",
    )
    (target_dir / "README.md").write_text(
        f"# {display_name}\n\n"
        f"- **Mod ID**: `{mod_id}`\n"
        f"- **Type**: C++20 C-ABI Extension (Manifest v3)\n"
        f"- **Shared Library**: `{so_name}`\n\n"
        f"## Build & Pack\n\n"
        f"```bash\n"
        f"cmake -S . -B build -DARK_SDK_ROOT=<path/to/sdk>\n"
        f"cmake --build build\n"
        f"ark pack --mod-dir . --add-file {so_name}=build/{so_name} --native-abi arm64-v8a "
        f"--key <your-key.priv.json> --out {mod_id}-0.1.0.amod\n"
        f"```\n",
        encoding="utf-8",
    )
    return target_dir


def verify_mod_directory(mod_dir: Path) -> Dict[str, Any]:
    """Validate a loose Mod directory (`mod.json` schema, entry script & optional spritesheets)."""
    mod_json_path = mod_dir / "mod.json" if mod_dir.is_dir() else mod_dir
    base_dir = mod_json_path.parent
    if not mod_json_path.is_file():
        raise FileNotFoundError(f"Missing mod.json at {mod_json_path}")

    manifest = validate_schemas.read_mod_manifest(mod_json_path)

    if "spritesheets" in manifest:
        sprite_atlas.parse_manifest_spritesheets(manifest)

    entry = manifest.get("entry_script", manifest.get("entry"))
    if isinstance(entry, str) and entry:
        if entry.endswith((".so", ".dylib", ".dll")):
            if not (base_dir / entry).is_file() and not (base_dir / "plugin.cpp").is_file():
                raise ValueError(f"Native entry_script '{entry}' has neither binary nor plugin.cpp")
        elif not (base_dir / entry).is_file():
            raise ValueError(f"entry_script '{entry}' does not exist in {base_dir}")

    if wasm_entry := manifest.get("wasm_entry"):
        binary = (base_dir / wasm_project.entry_path(wasm_entry)).resolve(strict=True)
        if not binary.is_relative_to(base_dir.resolve()):
            raise ValueError("wasm_entry resolves outside the mod directory")
        wasm_project.read_binary(binary)

    return {
        "kind": "mod_directory",
        "path": str(base_dir),
        "id": manifest["id"],
        "version": manifest["version"],
        "manifest_version": manifest.get("manifest_version", 1),
        "has_spritesheets": bool(manifest.get("spritesheets")),
    }


def _cmd_new(argv: Sequence[str]) -> int:
    ap = argparse.ArgumentParser(prog="ark new", description="Scaffold a new Lua or C++20 Mod project")
    ap.add_argument("mod_id", help="Unique Mod identifier (e.g. demo.my_hud)")
    lang = ap.add_mutually_exclusive_group()
    lang.add_argument("--lua", action="store_true", help="Scaffold a Lua Mod (Manifest v2, default)")
    lang.add_argument("--cpp", action="store_true", help="Scaffold a C++20 C-ABI Extension (Manifest v3)")
    lang.add_argument("--wasm-cpp", action="store_true", help="Scaffold freestanding C++20 WebAssembly")
    lang.add_argument("--wasm-rust", action="store_true", help="Scaffold a Rust no_std WebAssembly cdylib")
    ap.add_argument("--name", default="", help="Human-readable Mod display name")
    ap.add_argument("--author", default="ArkModAuthor", help="Author name")
    ap.add_argument("--out-dir", type=Path, default=None, help="Parent directory (default: current directory)")
    ap.add_argument("--with-spritesheet", action="store_true", help="Include starter assets/sprites/ and mod.json spritesheets config (Lua)")
    ap.add_argument("--force", action="store_true", help="Overwrite existing non-empty directory")
    args = ap.parse_args(argv)

    kind = next((name for name, selected in (
        ("cpp", args.cpp), ("wasm-cpp", args.wasm_cpp), ("wasm-rust", args.wasm_rust),
    ) if selected), "lua")
    created = scaffold_mod(
        args.mod_id,
        kind=kind,
        out_dir=args.out_dir,
        name=args.name,
        author=args.author,
        with_spritesheet=args.with_spritesheet and kind == "lua",
        force=args.force,
    )
    print(f"[OK] Scaffolded {kind.upper()} mod '{args.mod_id}' in {created}")
    return 0


def _cmd_build(argv: Sequence[str]) -> int:
    ap = argparse.ArgumentParser(prog="ark build", description="Build a freestanding WebAssembly Mod")
    ap.add_argument("--mod-dir", type=Path, default=Path("."))
    ap.add_argument("--clang", help="Clang or clang++ executable with wasm32 support")
    ap.add_argument("--cargo", help="Cargo executable with the wasm32-unknown-unknown target")
    ap.add_argument("--wasm-opt", help="Optional wasm-opt executable for size optimization")
    args = ap.parse_args(argv)
    binary = wasm_project.build(args.mod_dir, args.clang, args.cargo, args.wasm_opt)
    print(f"[OK] Built {binary}")
    return 0


def _cmd_pack(argv: Sequence[str]) -> int:
    ap = argparse.ArgumentParser(
        prog="ark pack",
        description="Pack & sign a Mod .amod archive with Cocos2d-x .plist + .png spritesheet batching",
    )
    ap.add_argument("--mod-dir", type=Path, default=Path("."), help="Mod directory containing mod.json (default: .)")
    ap.add_argument("--out", type=Path, default=None, help="Output .amod path (default: <mod_id>-<version>.amod)")
    key_grp = ap.add_mutually_exclusive_group(required=True)
    key_grp.add_argument("--key", type=Path, help="Ed25519 private key JSON (generated via `ark keygen`)")
    key_grp.add_argument("--dev-key", action="store_true", help="Sign with an ephemeral dev key (local testing only)")
    ap.add_argument("--publisher", default="")
    ap.add_argument("--native-abi", default="")
    ap.add_argument("--add-file", action="append", default=[], help="Extra rel=host_path entry")
    ap.add_argument("--compress", action="store_true", help="Use ZIP DEFLATE compression")
    ap.add_argument("--no-spritesheets", action="store_true", help="Skip build-time .plist + .png spritesheet packing")
    ap.add_argument("--auto-spritesheets", action="store_true", help="Auto-scan small loose PNGs under asset_root into an atlas")
    ap.add_argument("--auto-sprite-threshold", type=int, default=256, help="Max width/height px for auto-scanned PNGs (default: 256)")
    ap.add_argument("--max-atlas-size", type=int, default=2048, help="Max atlas texture dimension (default: 2048)")
    ap.add_argument("--atlas-padding", type=int, default=2, help="Sprite border padding in px (default: 2)")
    ap.add_argument("--keep-source-sprites", action="store_true", help="Keep original loose source PNGs alongside atlases")
    args = ap.parse_args(argv)

    mod_dir = args.mod_dir
    mod_json = mod_dir / "mod.json"
    if not mod_json.is_file():
        print(f"[ERROR] Missing mod.json in {mod_dir}", file=sys.stderr)
        return 1
    manifest = json.loads(mod_json.read_text(encoding="utf-8"))
    out_path = args.out or Path(f"{manifest.get('id', 'mod')}-{manifest.get('version', '0.1.0')}.amod")

    if args.dev_key:
        key_doc = _make_ephemeral_dev_key()
        print("[WARN] Signing .amod with an ephemeral dev key (not trusted for release distribution)", file=sys.stderr)
    else:
        key_doc = json.loads(args.key.read_text(encoding="utf-8"))

    extras: Dict[str, Path] = {}
    for item in args.add_file:
        rel, host_p = item.split("=", 1)
        extras[rel] = Path(host_p)

    pkg = amod_packager.pack_amod(
        mod_dir,
        out_path,
        key_doc,
        args.publisher,
        args.native_abi,
        extras,
        args.compress,
        pack_spritesheets=not args.no_spritesheets,
        auto_spritesheets=args.auto_spritesheets,
        auto_sprite_threshold=args.auto_sprite_threshold,
        max_atlas_size=args.max_atlas_size,
        atlas_padding=args.atlas_padding,
        keep_source_sprites=args.keep_source_sprites,
    )
    atlas_note = f", spritesheets={pkg['spritesheets_index']}" if "spritesheets_index" in pkg else ""
    print(f"[OK] Packed signed .amod: {out_path} ({pkg['id']}@{pkg['version']}, {len(pkg['files'])} files{atlas_note})")
    return 0


def _cmd_verify(argv: Sequence[str]) -> int:
    ap = argparse.ArgumentParser(
        prog="ark verify",
        description="Verify a signed .amod package (signature, SHA-256 inventory & bundled atlases) or a Mod directory",
    )
    ap.add_argument("target", type=Path, help="Path to a .amod archive, mod directory, or mod.json")
    ap.add_argument("--pubkey", type=Path, action="append", help="Trusted publisher public key JSON (repeatable)")
    ap.add_argument("--revocations", type=Path, help="Local AMOD revocations JSON")
    args = ap.parse_args(argv)

    target = args.target
    if target.is_dir() or target.name == "mod.json":
        info = verify_mod_directory(target)
        print(json.dumps(info, indent=2, ensure_ascii=False))
        return 0

    keys = amod_packager.read_public_keyring(args.pubkey) if args.pubkey else None
    pkg = amod_packager.verify_amod(target, trusted_keys=keys, revocations=args.revocations)
    print(json.dumps(pkg, indent=2, ensure_ascii=False))
    return 0


def _cmd_patch_apk(argv: Sequence[str]) -> int:
    import ark_patcher

    return ark_patcher.main(["patch", *argv])


def _cmd_patch_ipa(argv: Sequence[str]) -> int:
    import ark_patcher

    return ark_patcher.main(["patch-ipa", *argv])


def _cmd_upgrade_profile(argv: Sequence[str]) -> int:
    import upgrade_game_version

    return upgrade_game_version.main(list(argv))


def _cmd_dev(argv: Sequence[str]) -> int:
    if not argv or argv[0] in ("-h", "--help"):
        print(
            "usage: ark dev [--watch MOD_DIR | dap | handshake | ping | metrics | eval | repl | stack | vars | bp-set | bp-clear | rpc] [args...]\n\n"
            "  ark dev --watch MOD_DIR   Preflight and sync Lua, mod.json and .plist file changes\n"
            "Sub-modes:\n"
            "  ark dev dap [args...]   Start VS Code stdio DAP adapter (tools/ipc_client/ark_dap_adapter.py)\n"
            "  ark dev <cmd> [args...] Run loopback JSON-RPC 2.0 developer CLI / Lua REPL (tools/ipc_client/ark_dev_cli.py)"
        )
        return 0
    if argv[0] == "dap":
        import ark_dap_adapter

        return ark_dap_adapter.main(list(argv[1:]))
    import ark_dev_cli

    return ark_dev_cli.main(list(argv))


def _cmd_keygen(argv: Sequence[str]) -> int:
    return amod_packager.main(["keygen", *argv])


def _cmd_atlas(argv: Sequence[str]) -> int:
    return sprite_atlas.main(list(argv))


def _cmd_preview_web(argv: Sequence[str]) -> int:
    return webview_dev_preview.main(list(argv))


def run_self_test() -> int:
    with tempfile.TemporaryDirectory(prefix="ark_cli_selftest_") as td:
        tmp = Path(td)

        # 1. `ark new --lua --with-spritesheet` + `ark verify <dir>`
        assert main(["new", "demo.lua_hud", "--lua", "--with-spritesheet", "--out-dir", str(tmp)]) == 0
        lua_dir = tmp / "demo.lua_hud"
        assert (lua_dir / "mod.json").is_file() and (lua_dir / "main.lua").is_file()
        assert (lua_dir / "assets" / "sprites" / "icon.png").is_file()
        assert main(["verify", str(lua_dir)]) == 0

        # 2. `ark new --cpp` + `ark verify <dir>`
        assert main(["new", "demo.cpp_ext", "--cpp", "--out-dir", str(tmp)]) == 0
        cpp_dir = tmp / "demo.cpp_ext"
        assert (cpp_dir / "CMakeLists.txt").is_file() and (cpp_dir / "plugin.cpp").is_file()
        assert main(["verify", str(cpp_dir)]) == 0

        # 3. `ark keygen` + `ark pack` (spritesheets + auto-spritesheets) + `ark verify <.amod>`
        keys_dir = tmp / "keys"
        assert main(["keygen", "--key-id", "ark-cli-test", "--out-dir", str(keys_dir)]) == 0
        (lua_dir / "assets" / "badge.png").write_bytes(sprite_atlas.make_solid_rgba_png(24, 24, (255, 128, 0, 255)))
        out_amod = tmp / "demo.lua_hud-0.1.0.amod"
        assert (
            main(
                [
                    "pack",
                    "--mod-dir",
                    str(lua_dir),
                    "--key",
                    str(keys_dir / "ark-cli-test.priv.json"),
                    "--auto-spritesheets",
                    "--out",
                    str(out_amod),
                ]
            )
            == 0
        )
        assert main(["verify", str(out_amod), "--pubkey", str(keys_dir / "ark-cli-test.pub.json")]) == 0

        for opt, source in (("--wasm-cpp", "src/mod.cpp"), ("--wasm-rust", "src/lib.rs")):
            project_id = "demo." + opt.removeprefix("--")
            assert main(["new", project_id, opt, "--out-dir", str(tmp)]) == 0
            root = tmp / project_id
            assert (root / source).is_file()
            assert main(["pack", "--mod-dir", str(root), "--dev-key"]) == 1
            (root / "mod.wasm").write_bytes(wasm_project.MAGIC)
            assert main(["verify", str(root)]) == 0
            package = tmp / (project_id + ".amod")
            assert main(["pack", "--mod-dir", str(root), "--dev-key", "--out", str(package)]) == 0
            assert main(["verify", str(package)]) == 0

        # 4. `ark dev`, `ark dev dap`, & `ark preview-web` loopback self-tests
        assert main(["dev", "--self-test"]) == 0
        assert main(["dev", "dap", "--self-test"]) == 0
        assert main(["preview-web", "--self-test"]) == 0

        # 5. `ark atlas pack` + `ark atlas inspect`
        atlas_out = tmp / "standalone_atlas"
        assert (
            main(
                [
                    "atlas",
                    "pack",
                    str(lua_dir / "assets" / "sprites"),
                    "--mod-id",
                    "demo.lua_hud",
                    "--out-dir",
                    str(atlas_out),
                ]
            )
            == 0
        )
        assert (atlas_out / "main_0.plist").is_file() and (atlas_out / "main_0.png").is_file()
        assert main(["atlas", "inspect", str(atlas_out / "main_0.plist")]) == 0

    print("[PASS] ark_cli.py self-test: new(--lua/--cpp), keygen, pack(+atlas), verify, dev(ipc+dap) & atlas verified")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    args_list = list(sys.argv[1:] if argv is None else argv)
    if not args_list or args_list[0] in ("-h", "--help"):
        print(_TOP_LEVEL_HELP, end="")
        return 0
    if args_list[0] == "--self-test":
        return run_self_test()

    cmd, rest = args_list[0], args_list[1:]
    dispatch = {
        "new": _cmd_new,
        "build": _cmd_build,
        "pack": _cmd_pack,
        "verify": _cmd_verify,
        "patch-apk": _cmd_patch_apk,
        "patch-ipa": _cmd_patch_ipa,
        "upgrade-profile": _cmd_upgrade_profile,
        "dev": _cmd_dev,
        "preview-web": _cmd_preview_web,
        "keygen": _cmd_keygen,
        "atlas": _cmd_atlas,
    }
    handler = dispatch.get(cmd)
    if handler is None:
        print(f"[ERROR] Unknown command: {cmd!r}\n", file=sys.stderr)
        print(_TOP_LEVEL_HELP, end="", file=sys.stderr)
        return 2
    try:
        return handler(rest)
    except validate_schemas.ToolInstallationError as exc:
        print(f"[INSTALL ERROR] {exc}", file=sys.stderr)
        return 3
    except Exception as exc:
        print(f"[ERROR] {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
