#!/usr/bin/env python3
"""Unified Python tooling test suite (runnable under both `pytest` and `python -m unittest`)."""

from __future__ import annotations

import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest
from collections import defaultdict
from types import SimpleNamespace

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
REPO_ROOT = TOOLS_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import audit_sdk_static  # noqa: E402
import sdk_runtime_codegen  # noqa: E402
from rtti_dumper.function_relocation import (  # noqa: E402
    FunctionRelocator,
    _fingerprint,
    function_ranges,
    layout_invariant_digest,
)
from rtti_dumper.layout_relocation import (  # noqa: E402
    recover_aligned_struct_offsets,
    recover_node_offsets,
    recover_primary_slots,
)
from upgrade_game_version import reconcile_reference_votes  # noqa: E402


def _run_tool(rel_script: str, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(REPO_ROOT / rel_script), *args],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        check=False,
    )


class ToolsSelfTestSuite(unittest.TestCase):
    def _assert_tool_ok(self, rel_script: str, *args: str) -> None:
        proc = _run_tool(rel_script, *args)
        self.assertEqual(
            proc.returncode,
            0,
            msg=f"{rel_script} {' '.join(args)} failed (rc={proc.returncode}):\n{proc.stdout}\n{proc.stderr}",
        )

    def test_mini_yaml_self_test(self) -> None:
        self._assert_tool_ok("tools/mini_yaml.py", "--self-test")

    def test_gen_module_topology_self_test(self) -> None:
        self._assert_tool_ok("tools/gen_module_topology.py", "--self-test")

    def test_sdk_idl_self_test(self) -> None:
        self._assert_tool_ok("tools/sdk_idl.py", "--self-test")

    def test_check_c_abi_self_test(self) -> None:
        self._assert_tool_ok("tools/check_c_abi.py", "--self-test")

    def test_gen_binding_profile_check(self) -> None:
        self._assert_tool_ok("tools/gen_binding_profile.py", "--check")

    def test_gen_binding_facts_snapshot_check_all_and_self_test(self) -> None:
        self._assert_tool_ok("tools/gen_binding_facts_snapshot.py", "--check-all")
        self._assert_tool_ok("tools/gen_binding_facts_snapshot.py", "--self-test")

    def test_pack_extension_manifests_check(self) -> None:
        self._assert_tool_ok("tools/pack_extension_manifests.py", "--check")

    def test_amod_packager_self_test(self) -> None:
        self._assert_tool_ok("tools/amod_packager.py", "--self-test")

    def test_ipc_dev_cli_self_test(self) -> None:
        self._assert_tool_ok("tools/ipc_client/ark_dev_cli.py", "--self-test")

    def test_ipc_dap_adapter_self_test(self) -> None:
        self._assert_tool_ok("tools/ipc_client/ark_dap_adapter.py", "--self-test")

    def test_webview_dev_preview_self_test(self) -> None:
        self._assert_tool_ok("tools/webview_dev_preview.py", "--self-test")

    def test_watch_files_includes_web_assets(self) -> None:
        import sys as _sys

        ipc_dir = str(TOOLS_DIR / "ipc_client")
        if ipc_dir not in _sys.path:
            _sys.path.insert(0, ipc_dir)
        import ark_dev_cli

        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            (root / "mod.json").write_text('{"id":"demo.web"}', encoding="utf-8")
            (root / "main.lua").write_text("return true", encoding="utf-8")
            (root / "ui").mkdir()
            (root / "ui" / "index.html").write_text("<h1>Hi</h1>", encoding="utf-8")
            (root / "ui" / "styles.css").write_text("body{}", encoding="utf-8")
            (root / "ui" / "app.js").write_text("console.log(1);", encoding="utf-8")
            (root / "ui" / "icon.svg").write_text("<svg/>", encoding="utf-8")
            (root / "ui" / "ignore.bin").write_bytes(b"\x00\x01")
            watched = ark_dev_cli.watch_files(root)
            self.assertIn("ui/index.html", watched)
            self.assertIn("ui/styles.css", watched)
            self.assertIn("ui/app.js", watched)
            self.assertIn("ui/icon.svg", watched)
            self.assertNotIn("ui/ignore.bin", watched)

    def test_audit_runtime_ast_self_test_and_contracts(self) -> None:
        self._assert_tool_ok("tools/audit_runtime_ast.py", "--self-test")

    def test_upgrade_game_version_self_test(self) -> None:
        self._assert_tool_ok("tools/upgrade_game_version.py", "--self-test")

    def test_manifest_entry_and_budget_contract(self) -> None:
        import json
        import ark_cli
        import wasm_project

        cases = json.loads((REPO_ROOT / "tests/fixtures/manifest_cases.json").read_text(encoding="utf-8"))
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp) / "示例 Mod"
            root.mkdir()
            (root / "main.lua").write_text("return true", encoding="utf-8")
            (root / "main.wasm").write_bytes(wasm_project.MAGIC)
            for case in cases:
                manifest = case["manifest"]
                with self.subTest(mod=manifest["id"]):
                    (root / "mod.json").write_text(json.dumps(manifest), encoding="utf-8")
                    if field := case["error_field"]:
                        with self.assertRaisesRegex(ValueError, field):
                            ark_cli.verify_mod_directory(root)
                    else:
                        self.assertEqual(ark_cli.verify_mod_directory(root)["id"], manifest["id"])

    def test_installed_cli_readonly_and_install_error_separation(self) -> None:
        import io
        import os
        import shutil
        import stat
        from contextlib import redirect_stderr
        from unittest.mock import patch

        import ark_cli
        import validate_schemas

        # 1. Broken tool installation vs user manifest error return distinct exit codes and prefixes
        with tempfile.TemporaryDirectory() as tmp:
            mod_dir = pathlib.Path(tmp) / "demo.user"
            mod_dir.mkdir()
            (mod_dir / "mod.json").write_text("{not-json", encoding="utf-8")
            err_buf = io.StringIO()
            with redirect_stderr(err_buf):
                rc_user = ark_cli.main(["verify", str(mod_dir)])
            self.assertEqual(rc_user, 1)
            self.assertIn("[ERROR]", err_buf.getvalue())
            self.assertNotIn("[INSTALL ERROR]", err_buf.getvalue())

            (mod_dir / "mod.json").write_text(
                '{"manifest_version":2,"id":"demo.ok","version":"1.0.0","entry_script":"main.lua"}',
                encoding="utf-8",
            )
            (mod_dir / "main.lua").write_text("return true\n", encoding="utf-8")
            install_buf = io.StringIO()
            with (
                patch.object(validate_schemas, "TOOLS_DIR", pathlib.Path(tmp) / "site-packages"),
                patch.object(validate_schemas.resources, "files", side_effect=ModuleNotFoundError("ark_schemas")),
                redirect_stderr(install_buf),
            ):
                rc_install = ark_cli.main(["verify", str(mod_dir)])
            self.assertEqual(rc_install, 3)
            self.assertIn("[INSTALL ERROR]", install_buf.getvalue())

        # 2. Simulate an installed read-only site-packages outside the repository tree
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            site_dir = tmp_path / "ro_site"
            site_dir.mkdir()
            for mod_name in (
                "amod_packager.py",
                "ark_cli.py",
                "mini_yaml.py",
                "sprite_atlas.py",
                "validate_schemas.py",
                "wasm_project.py",
                "webview_dev_preview.py",
            ):
                shutil.copy2(REPO_ROOT / "tools" / mod_name, site_dir / mod_name)
            schema_pkg = site_dir / "ark_schemas"
            schema_pkg.mkdir()
            (schema_pkg / "__init__.py").write_text("", encoding="utf-8")
            for schema_file in (REPO_ROOT / "schemas").glob("*.schema.json"):
                shutil.copy2(schema_file, schema_pkg / schema_file.name)

            # Mark every file and directory in simulated site-packages read-only
            all_ro = sorted(site_dir.rglob("*"), reverse=True) + [site_dir]
            for entry in all_ro:
                entry.chmod(entry.stat().st_mode & ~(stat.S_IWUSR | stat.S_IWGRP | stat.S_IWOTH))

            work_dir = tmp_path / "只读验证 Mod"
            work_dir.mkdir()
            env = {k: v for k, v in os.environ.items() if k != "PYTHONPATH"}
            env["PYTHONPATH"] = str(site_dir)
            env["PYTHONDONTWRITEBYTECODE"] = "1"
            try:
                def run_cli(*args: str) -> subprocess.CompletedProcess[str]:
                    return subprocess.run(
                        [sys.executable, "-I", "-B", "-X", "utf8", "-c",
                         f"import sys; sys.path.insert(0, {str(site_dir)!r}); import ark_cli; raise SystemExit(ark_cli.main({list(args)!r}))"],
                        cwd=work_dir,
                        env=env,
                        capture_output=True,
                        text=True,
                        encoding="utf-8",
                        errors="replace",
                        check=False,
                    )

                before_files = sorted(p.relative_to(site_dir).as_posix() for p in site_dir.rglob("*"))
                p_new = run_cli("new", "audit.ro_demo", "--lua")
                self.assertEqual(p_new.returncode, 0, p_new.stdout + p_new.stderr)
                p_ver = run_cli("verify", "audit.ro_demo")
                self.assertEqual(p_ver.returncode, 0, p_ver.stdout + p_ver.stderr)
                p_pack = run_cli("pack", "--mod-dir", "audit.ro_demo", "--out", "audit.ro.amod", "--dev-key")
                self.assertEqual(p_pack.returncode, 0, p_pack.stdout + p_pack.stderr)
                p_amod = run_cli("verify", "audit.ro.amod")
                self.assertEqual(p_amod.returncode, 0, p_amod.stdout + p_amod.stderr)
                after_files = sorted(p.relative_to(site_dir).as_posix() for p in site_dir.rglob("*"))
                self.assertEqual(after_files, before_files)
            finally:
                for entry in reversed(all_ro):
                    try:
                        entry.chmod(entry.stat().st_mode | stat.S_IWUSR)
                    except OSError:
                        pass

    def test_validate_schemas_self_test(self) -> None:
        self._assert_tool_ok("tools/validate_schemas.py", "--self-test")

    def test_gen_repo_stats_check_and_self_test(self) -> None:
        self._assert_tool_ok("tools/gen_repo_stats.py", "--self-test")
        self._assert_tool_ok("tools/gen_repo_stats.py", "--check")

    def test_gen_api_binding_cost_graph_check_and_self_test(self) -> None:
        self._assert_tool_ok("tools/gen_api_binding_cost_graph.py", "--self-test")
        self._assert_tool_ok("tools/gen_api_binding_cost_graph.py", "--check")

    def test_check_generated_artifacts_self_test(self) -> None:
        self._assert_tool_ok("tools/check_generated_artifacts.py", "--self-test")

    def test_arkbind_v3_migration_preserves_profile_maps(self) -> None:
        import json

        from arkbind_codegen import DOMAINS, SOURCE, read_sources
        from migrate_binding_profile_v3 import METADATA_KEYS, migrate_profile

        model = read_sources()
        for path in sorted((REPO_ROOT / "bindings/profiles").glob("*.profile.json")):
            stored = json.loads(path.read_bytes())
            original = {key: value for key, value in stored.items() if key not in METADATA_KEYS}
            original["schema_version"] = 2
            self.assertEqual(migrate_profile(original, model), stored)
            self.assertEqual(migrate_profile(stored, model), stored)
        with tempfile.TemporaryDirectory() as tmp:
            declarations = pathlib.Path(tmp)
            for domain in DOMAINS:
                source = SOURCE / f"{domain}.arkbind"
                content = source.read_text(encoding="utf-8")
                if domain == "systems":
                    content = content.replace(
                        'class UserData [rtti("UserData"), reflect(forbidden)] {',
                        'class UserData [rtti("UserData"), reflect(forbidden)] {\n'
                        '    field int32 test @ key("UserData.test") [ro];',
                    )
                (declarations / source.name).write_text(content, encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "forbidden class"):
                read_sources(declarations)

    def test_function_ranges_cross_check_fde_extent(self) -> None:
        frame_addr, header_addr, text_addr = 0x4000, 0x5000, 0x7000
        cie = b"\0\0\0\0\x01zR\0\x01\x7c\x1e\x01\x1b"
        fde_offset = len(cie) + 4
        frame = struct.pack("<I", len(cie)) + cie + struct.pack(
            "<IIii", 12, fde_offset + 4, text_addr - frame_addr - fde_offset - 8, 32,
        )
        header = struct.pack(
            "<BBBBiIii", 1, 0x1b, 3, 0x3b, frame_addr - header_addr - 4, 1,
            text_addr - header_addr, frame_addr + fde_offset - header_addr,
        )
        contents = {".eh_frame": frame, ".eh_frame_hdr": header, ".text": bytes(32)}
        sections = {
            name: {"addr": addr, "size": len(contents[name])}
            for name, addr in ((".eh_frame", frame_addr), (".eh_frame_hdr", header_addr), (".text", text_addr))
        }
        image = SimpleNamespace(sections=sections, read_section_at=lambda name, *_args: contents[name])
        self.assertEqual(function_ranges(image), {text_addr: 32})
        contents[".eh_frame"] = frame[:-4] + struct.pack("<i", 36)
        self.assertEqual(function_ranges(image), {})

    def test_function_relocation_rejects_indistinguishable_clones(self) -> None:
        def make_index(base: int, with_clone: bool, *, changed_body: bool = False) -> SimpleNamespace:
            nop, ret = 0xd503201f, 0xd65f03c0
            callees = (base + 0x80, base + 0x100) if with_clone else (base + 0x80,)
            immediate = 0x52800120 if changed_body else 0x52800100
            bodies = {address: (immediate, nop, nop, ret) for address in callees}
            for index in range(2):
                address = base + 0x200 + index * 0x40
                bl = 0x94000000 | (((callees[0] - address) // 4) & 0x3ffffff)
                bodies[address] = (bl, 0x52800000 + 32 * index, nop, nop, nop, nop, nop, ret)
            functions = {}
            digests = defaultdict(list)
            for address, words in bodies.items():
                code = struct.pack(f"<{len(words)}I", *words)
                functions[address] = _fingerprint(code, address)
                digests[functions[address].digest].append(address)
            return SimpleNamespace(
                functions=functions, by_digest=digests, export_names={}, plt={}, got={}, rtti_refs={},
                slots={base + 0x200: {("DemoCaller", 2)}} if changed_body else {},
                containing=lambda address: address if address in functions else None, string_at=lambda _: None,
            )

        old = make_index(0x1000, False)
        new = make_index(0x2000, False)
        match = FunctionRelocator(old, new)
        self.assertEqual(match.resolve(0x1080), ("function_body_and_callers", 0x2080))
        new_with_clone = FunctionRelocator(old, make_index(0x2000, True))
        self.assertEqual(new_with_clone.resolve(0x1080), ("function_clone_ambiguous", None))
        old.slots[0x1200] = {("DemoCaller", 2)}
        new_with_changes = FunctionRelocator(old, make_index(0x2000, False, changed_body=True))
        self.assertEqual(new_with_changes.resolve(0x1080), ("changed_body_review_required", 0x2080))

    def test_adrp_provenance_survives_only_consistent_loop_edges(self) -> None:
        def code(global_offset: int, field_offset: int = 2, *, overwrite_page: bool = False) -> bytes:
            words = (
                0x90000013,  # ADRP x19, current page
                0xf9400268 | (global_offset << 10),  # LDR x8, [x19, #offset]
                0xaa0003f3 if overwrite_page else 0xd503201f,  # MOV x19, x0 or NOP
                0x35ffffc0,  # CBNZ w0, the load at index 1
                0xf9400001 | (field_offset << 10),  # LDR x1, [x0, #field]
                0xd65f03c0,
            )
            return struct.pack("<6I", *words)

        source = _fingerprint(code(4), 0x1000)
        target = _fingerprint(code(8), 0x2000)
        self.assertEqual(source.digest, target.digest)
        self.assertEqual(source.data_refs, {4: 0x1020})
        self.assertEqual(target.data_refs, {4: 0x2040})
        self.assertNotEqual(target.digest, _fingerprint(code(8, field_offset=3), 0x2000).digest)
        clobbered = _fingerprint(code(4, overwrite_page=True), 0x1000)
        self.assertEqual(clobbered.data_refs, {})
        self.assertNotEqual(clobbered.digest, _fingerprint(code(8, overwrite_page=True), 0x1000).digest)

    def test_vtable_slot_relocation_checks_the_named_owner_and_uniqueness(self) -> None:
        source = {"AppDelegate": SimpleNamespace(vfunc_count=2, vfuncs=[0x1000, 0x1010])}
        target = {"AppDelegate": SimpleNamespace(vfunc_count=3, vfuncs=[0x2010, 0x2030, 0x2000])}
        matcher = SimpleNamespace(
            source=SimpleNamespace(containing=lambda address: address),
            resolve=lambda address: ("dynamic_symbol", address + 0x1000),
        )
        slots = {"AppDelegateSlots.ExpectedSlotCount": 2, "AppDelegateSlots.ApplicationDidFinishLaunching": 0}
        recovered = recover_primary_slots(source, target, slots, matcher)
        self.assertEqual(recovered["AppDelegateSlots.ExpectedSlotCount"]["value"], 3)
        self.assertEqual(recovered["AppDelegateSlots.ApplicationDidFinishLaunching"]["value"], 2)
        target["AppDelegate"].vfuncs[0] = 0x2000
        recovered = recover_primary_slots(source, target, slots, matcher)
        self.assertNotIn("AppDelegateSlots.ApplicationDidFinishLaunching", recovered)

    def test_reference_votes_require_agreement_and_never_override_conflict(self) -> None:
        self.assertEqual(
            reconcile_reference_votes("function_digest_unmatched", None, {"release_a": 0x1000}),
            ("function_digest_unmatched", None),
        )
        self.assertEqual(
            reconcile_reference_votes("function_digest_unmatched", None, {"release_a": 0x1000, "release_b": 0x1000}),
            ("reference_consensus", 0x1000),
        )
        self.assertEqual(
            reconcile_reference_votes("function_body_and_reference", 0x2000, {"release_a": 0x1000, "release_b": 0x1000}),
            ("conflicting_reference_bindings", None),
        )
        self.assertEqual(
            reconcile_reference_votes("function_call_conflict", None, {"release_a": 0x1000, "release_b": 0x1000}),
            ("function_call_conflict", None),
        )

    def test_node_field_relocation_checks_both_verified_getters(self) -> None:
        owner = "N7cocos2d4NodeE"
        source = {owner: SimpleNamespace(vfuncs=[0x1000])}
        target = {owner: SimpleNamespace(vfuncs=[0x2000])}
        slot = "CocosNodeSlots.GetTag"
        field = "CocosNodeOffsets.Tag"
        old_code = struct.pack("<II", 0xb9400000 | (86 << 10), 0xd65f03c0)
        new_code = struct.pack("<II", 0xb9400000 | (87 << 10), 0xd65f03c0)
        matcher = SimpleNamespace(
            source=SimpleNamespace(
                functions={0x1000: SimpleNamespace(size=8)},
                elf=SimpleNamespace(read_code_at=lambda *_args: old_code),
            ),
            target=SimpleNamespace(
                functions={0x2000: SimpleNamespace(size=8)},
                elf=SimpleNamespace(read_code_at=lambda *_args: new_code),
            ),
        )
        args = (source, target, {slot: 0}, {slot: {"value": 0}})
        self.assertEqual(recover_node_offsets(*args, {field: 344}, matcher), {field: 348})
        self.assertEqual(recover_node_offsets(*args, {field: 340}, matcher), {})
        new_code = struct.pack("<II", 0xb9400020 | (87 << 10), 0xd65f03c0)
        self.assertEqual(recover_node_offsets(*args, {field: 344}, matcher), {})

    def test_vtable_scoped_slots_and_aligned_struct_offset_recovery(self) -> None:
        # Synthetic GameScene & LogicNote vtable methods whose struct offsets shift by +8 bytes.
        # Slot 0: unique anchored method; Slot 1: 8-byte leaf getter clone (recovered via vtable window);
        # Slot 2: 24-byte method reading [x0, #0x58] -> [x0, #0x60] and child [x8, #0x1c] -> [x8, #0x20].
        ret = 0xD65F03C0
        nop = 0xD503201F
        # Anchor: distinctive 6-instruction sequence
        anch_words = (0x52801110, 0x52802221, 0x0B010000, nop, nop, ret)
        # Leaf getter: ldrb w0, [x0, #0x49a]; ret
        leaf_old = (0x39400000 | (0x49A << 10), ret)
        leaf_new = (0x39400000 | (0x4A2 << 10), ret)
        # Aligned method: mov x19, x0; ldr w9, [x19, #0x58]; ldr x8, [x19, #0x478]; ldr w10, [x8, #0x40]; ret
        def make_aligned(id_off: int, gm_off: int, gm_field: int) -> tuple[int, ...]:
            return (
                0xAA0003F3,  # mov x19, x0
                0xB9400269 | ((id_off // 4) << 10),  # ldr w9, [x19, #id_off]
                0xF9400268 | ((gm_off // 8) << 10),  # ldr x8, [x19, #gm_off]
                0xB940010A | ((gm_field // 4) << 10),  # ldr w10, [x8, #gm_field]
                nop,
                ret,
            )

        def make_idx(base: int, leaf: tuple[int, ...], aligned: tuple[int, ...]) -> SimpleNamespace:
            bodies = {
                base + 0x00: anch_words,
                base + 0x40: leaf,
                base + 0x80: aligned,
            }
            code_map = {addr: struct.pack(f"<{len(ws)}I", *ws) for addr, ws in bodies.items()}
            functions = {}
            by_digest = defaultdict(list)
            by_layout = defaultdict(list)
            for addr, raw in code_map.items():
                fc = _fingerprint(raw, addr)
                functions[addr] = fc
                by_digest[fc.digest].append(addr)
                if len(raw) >= 16:
                    by_layout[layout_invariant_digest(raw, addr)].append(addr)
            return SimpleNamespace(
                functions=functions,
                by_digest=by_digest,
                by_layout_digest=by_layout,
                export_names={},
                plt={},
                got={},
                rtti_refs={},
                slots={base + 0x00: {("GameScene", 0)}},
                containing=lambda a: a if a in functions else None,
                string_at=lambda _: None,
                elf=SimpleNamespace(read_code_at=lambda addr, sz: code_map[addr][:sz]),
            )

        old_idx = make_idx(0x1000, leaf_old, make_aligned(0x58, 0x478, 0x40))
        new_idx = make_idx(0x2000, leaf_new, make_aligned(0x60, 0x480, 0x44))
        reloc = FunctionRelocator(old_idx, new_idx)

        old_vt = {"GameScene": SimpleNamespace(vfunc_count=3, vfuncs=[0x1000, 0x1040, 0x1080])}
        new_vt = {"GameScene": SimpleNamespace(vfunc_count=3, vfuncs=[0x2000, 0x2040, 0x2080])}
        slots = {
            "GameplaySeams.GameSceneExpectedSlots": 3,
            "GameplaySeams.GameSceneInitSlot": 0,
            "GameplaySeams.GameSceneIsFinishedSlot": 1,
            "GameplaySeams.GameSceneUpdateSlot": 2,
        }
        rec_slots = recover_primary_slots(old_vt, new_vt, slots, reloc)
        self.assertEqual(rec_slots["GameplaySeams.GameSceneIsFinishedSlot"]["value"], 1)
        self.assertEqual(rec_slots["GameplaySeams.GameSceneUpdateSlot"]["value"], 2)

        base_profile = {
            "struct_offsets": {
                "GameplaySeams.GameSceneIsFinishedOffset": 0x49A,
                "GameplaySeams.GameSceneGameModelOffset": 0x478,
                "GameplaySeams.GameLogicChartOffset": 0x40,
            }
        }
        rec_offs, ev_map = recover_aligned_struct_offsets(old_vt, new_vt, base_profile, {}, reloc)
        self.assertEqual(rec_offs["GameplaySeams.GameSceneIsFinishedOffset"], 0x4A2)
        self.assertEqual(rec_offs["GameplaySeams.GameSceneGameModelOffset"], 0x480)
        # 1-hop child pointer edge GameScene -> GameModel recovers GameModel field offset too!
        self.assertEqual(rec_offs["GameplaySeams.GameLogicChartOffset"], 0x44)
        self.assertEqual(ev_map["GameplaySeams.GameLogicChartOffset"]["evidence"], "aligned_instruction_consensus")

        # Conflict test: if two aligned methods disagree on 0x478 -> {0x480, 0x488}, reject cleanly (0 false positives)
        conflict_old = make_idx(0x1000, leaf_old, make_aligned(0x58, 0x478, 0x40))
        conflict_new = make_idx(0x2000, leaf_new, make_aligned(0x60, 0x488, 0x44))
        # Put both old/new variants in two slots of GameScene
        conflict_old.functions[0x10C0] = _fingerprint(struct.pack("<6I", *make_aligned(0x58, 0x478, 0x40)), 0x10C0)
        conflict_new.functions[0x20C0] = _fingerprint(struct.pack("<6I", *make_aligned(0x60, 0x480, 0x44)), 0x20C0)
        old_code_ext = dict({0x1000: old_idx.elf.read_code_at(0x1000, 24), 0x1040: old_idx.elf.read_code_at(0x1040, 8), 0x1080: old_idx.elf.read_code_at(0x1080, 24), 0x10C0: struct.pack("<6I", *make_aligned(0x58, 0x478, 0x40))})
        new_code_ext = dict({0x2000: new_idx.elf.read_code_at(0x2000, 24), 0x2040: new_idx.elf.read_code_at(0x2040, 8), 0x2080: struct.pack("<6I", *make_aligned(0x60, 0x488, 0x44)), 0x20C0: struct.pack("<6I", *make_aligned(0x60, 0x480, 0x44))})
        conflict_old.elf = SimpleNamespace(read_code_at=lambda a, s: old_code_ext[a][:s])
        conflict_new.elf = SimpleNamespace(read_code_at=lambda a, s: new_code_ext[a][:s])
        conflict_old.containing = lambda a: a if a in conflict_old.functions else None
        conflict_new.containing = lambda a: a if a in conflict_new.functions else None
        # Anchor both slots 2 and 3 uniquely via distinct anchors so both participate
        old_vt_c = {"GameScene": SimpleNamespace(vfunc_count=4, vfuncs=[0x1000, 0x1040, 0x1080, 0x10C0])}
        new_vt_c = {"GameScene": SimpleNamespace(vfunc_count=4, vfuncs=[0x2000, 0x2040, 0x2080, 0x20C0])}
        sym_res = {
            "GameScene::s2": {"status": "relocated", "old_rva": "0x1080", "new_rva": "0x2080"},
            "GameScene::s3": {"status": "relocated", "old_rva": "0x10c0", "new_rva": "0x20c0"},
        }
        rec_conflict, _ = recover_aligned_struct_offsets(
            old_vt_c, new_vt_c, base_profile, sym_res, FunctionRelocator(conflict_old, conflict_new)
        )
        self.assertNotIn("GameplaySeams.GameSceneGameModelOffset", rec_conflict)

    def test_event_catalog_rejects_capacity_overflow(self) -> None:
        cap = sdk_runtime_codegen.read_fast_slot_capacity(REPO_ROOT)
        self.assertGreater(cap, 0)
        ok_mod = [{
            "domain": "synthetic",
            "events": [
                {"id": f"ev_{i}", "frequency": "lifecycle", "thread": "any", "cpp_type": f"Ev{i}"}
                for i in range(cap)
            ],
        }]
        _, _, _, ok_errs = sdk_runtime_codegen.collect_and_validate_events(ok_mod, fast_slot_capacity=cap)
        self.assertEqual(ok_errs, [])

        bad_mod = [{
            "domain": "synthetic",
            "events": [
                {"id": f"ev_{i}", "frequency": "lifecycle", "thread": "any", "cpp_type": f"Ev{i}"}
                for i in range(cap + 1)
            ],
        }]
        _, _, _, bad_errs = sdk_runtime_codegen.collect_and_validate_events(bad_mod, fast_slot_capacity=cap)
        self.assertTrue(any("kFastSlotCapacity" in e for e in bad_errs), f"Expected capacity error, got {bad_errs}")

    def test_retired_abi_comment_and_doc_link_hygiene_gates(self) -> None:
        # 1. Clean repo passes both gates
        self.assertEqual(audit_sdk_static.find_retired_abi_comment_hits(REPO_ROOT), [])
        self.assertEqual(audit_sdk_static.find_broken_doc_links(REPO_ROOT), [])

        # 2. Negative tests on synthetic temp tree
        with tempfile.TemporaryDirectory() as td:
            tmp = pathlib.Path(td)
            (tmp / "core").mkdir(parents=True)
            (tmp / "extensions" / "demo").mkdir(parents=True)
            (tmp / "core" / "good.hpp").write_text(
                "// ArkReplayAPI v1.0 over ArkHostAPI v2.0 (C-ABI v2.0)\n"
                'const char* s = "C-ABI v1.1 in string literal is ignored";\n',
                encoding="utf-8",
            )
            (tmp / "extensions" / "demo" / "bad.cpp").write_text(
                "/* Consumes `ArkHostAPI` v1.1 thunks */\nvoid f() {}\n",
                encoding="utf-8",
            )
            hits = audit_sdk_static.find_retired_abi_comment_hits(tmp)
            self.assertEqual(hits, ["extensions/demo/bad.cpp:1"])

            (tmp / "docs").mkdir(parents=True)
            (tmp / "docs" / "real.md").write_text("# Real\n", encoding="utf-8")
            (tmp / "README.md").write_text(
                "[ok](docs/real.md#sec) [ext](https://example.com) [broken](docs/missing.md)\n",
                encoding="utf-8",
            )
            broken = audit_sdk_static.find_broken_doc_links(tmp, docs=("README.md",))
            self.assertEqual(broken, ["README.md -> docs/missing.md"])

    def test_macho_ipa_verifier_and_injector(self) -> None:
        sys.path.insert(0, str(REPO_ROOT / "tools" / "patcher"))
        import json
        import plistlib
        import zipfile

        import macho_ipa

        def make_synthetic_macho(
            *,
            filetype: int,
            dylib_id: str = "",
            exports: list[str] = (),
            load_dylibs: list[str] = (),
            rpaths: list[str] = (),
            cryptid: int = 0,
            add_code_sig: bool = False,
        ) -> bytes:
            cmds: list[bytes] = []
            # LC_SEGMENT_64 __TEXT with 1 section __text starting at file offset 0x4000
            seg_text = bytearray(72 + 80)
            struct.pack_into("<II", seg_text, 0, macho_ipa.LC_SEGMENT_64, len(seg_text))
            seg_text[8:14] = b"__TEXT"
            struct.pack_into("<QQQQIIII", seg_text, 24, 0x100000000, 0x8000, 0, 0x8000, 5, 5, 1, 0)
            seg_text[72:78] = b"__text"
            seg_text[88:94] = b"__TEXT"
            struct.pack_into("<QQI", seg_text, 104, 0x100004000, 0x100, 0x4000)
            cmds.append(bytes(seg_text))

            # __LINKEDIT starting at 0x8000
            sig_blob = b"\xfa\xde\x0c\xc0" + b"\x00" * 60 if add_code_sig else b""
            strtab = bytearray(b"\x00")
            nlists = bytearray()
            for sym in exports:
                off = len(strtab)
                strtab.extend(sym.encode("ascii") + b"\x00")
                nlists.extend(struct.pack("<IBBHQ", off, macho_ipa.N_EXT | macho_ipa.N_SECT, 1, 0, 0x100004000))
            symoff = 0x8000
            stroff = symoff + len(nlists)
            sigoff = stroff + len(strtab)
            linkedit_size = len(nlists) + len(strtab) + len(sig_blob)

            seg_le = bytearray(72)
            struct.pack_into("<II", seg_le, 0, macho_ipa.LC_SEGMENT_64, 72)
            seg_le[8:18] = b"__LINKEDIT"
            struct.pack_into("<QQQQIIII", seg_le, 24, 0x100008000, 0x4000, 0x8000, linkedit_size, 1, 1, 0, 0)
            cmds.append(bytes(seg_le))

            # LC_UUID
            cmds.append(struct.pack("<II", macho_ipa.LC_UUID, 24) + bytes.fromhex("00112233445566778899aabbccddeeff"))
            # LC_BUILD_VERSION (iOS 14.0, SDK 16.5)
            cmds.append(struct.pack("<IIIIII", macho_ipa.LC_BUILD_VERSION, 24, macho_ipa.PLATFORM_IOS, 0x000E0000, 0x00100500, 0))
            # LC_ENCRYPTION_INFO_64 (24 bytes: cmd, cmdsize, cryptoff, cryptsize, cryptid, pad)
            cmds.append(struct.pack("<IIIIII", macho_ipa.LC_ENCRYPTION_INFO_64, 24, 0x4000, 0x100, cryptid, 0))
            # LC_SYMTAB
            cmds.append(struct.pack("<IIIIII", macho_ipa.LC_SYMTAB, 24, symoff, len(exports), stroff, len(strtab)))
            if dylib_id:
                raw = dylib_id.encode("utf-8") + b"\x00"
                csz = (24 + len(raw) + 7) & ~7
                cmds.append(struct.pack("<IIIIII", macho_ipa.LC_ID_DYLIB, csz, 24, 2, 0x10000, 0x10000) + raw + b"\x00" * (csz - 24 - len(raw)))
            for lib in load_dylibs:
                cmds.append(macho_ipa._build_lc_load_dylib(lib))
            for rp in rpaths:
                cmds.append(macho_ipa._build_lc_rpath(rp))
            if add_code_sig:
                cmds.append(struct.pack("<IIII", macho_ipa.LC_CODE_SIGNATURE, 16, sigoff, len(sig_blob)))

            cmd_blob = b"".join(cmds)
            hdr = struct.pack("<IIIIIIII", macho_ipa.MH_MAGIC_64, macho_ipa.CPU_TYPE_ARM64, 0, filetype, len(cmds), len(cmd_blob), 0, 0)
            out = bytearray(0x8000)
            out[0:32] = hdr
            out[32 : 32 + len(cmd_blob)] = cmd_blob
            out.extend(nlists)
            out.extend(strtab)
            out.extend(sig_blob)
            return bytes(out)

        with tempfile.TemporaryDirectory() as td:
            tmp = pathlib.Path(td)
            loader = tmp / "libarkloader.dylib"
            loader.write_bytes(make_synthetic_macho(
                filetype=macho_ipa.MH_DYLIB,
                dylib_id="@rpath/libarkloader.dylib",
                exports=["_ark_get_host_api"],
                load_dylibs=["/usr/lib/libc++.1.dylib"],
            ))
            self.assertTrue(macho_ipa.verify_loader_macho(loader, verbose=False))

            ext = tmp / "libark_demo_ext.dylib"
            ext.write_bytes(make_synthetic_macho(
                filetype=macho_ipa.MH_DYLIB,
                dylib_id="@rpath/libark_demo_ext.dylib",
                exports=["_ark_mod_min_api_version", "_ark_mod_init", "_ark_mod_shutdown"],
                load_dylibs=["/usr/lib/libc++.1.dylib"],
            ))
            self.assertTrue(macho_ipa.verify_extension_macho(ext, verbose=False))

            bad_ext = tmp / "libark_bad_ext.dylib"
            bad_ext.write_bytes(make_synthetic_macho(
                filetype=macho_ipa.MH_DYLIB,
                dylib_id="@rpath/libark_bad_ext.dylib",
                exports=["_ark_mod_min_api_version", "_ark_mod_init", "_ark_mod_shutdown"],
                load_dylibs=["@rpath/libarkloader.dylib"],
            ))
            self.assertFalse(macho_ipa.verify_extension_macho(bad_ext, verbose=False))

            # Encrypted binary must be rejected
            enc_exe = make_synthetic_macho(filetype=macho_ipa.MH_EXECUTE, cryptid=1)
            with self.assertRaises(ValueError):
                macho_ipa.inject_dylib_into_macho(enc_exe, "@rpath/libarkloader.dylib")

            # Default iOS bundle ID derivation & validation (mirrors Android gem.arc.aml / gem.arc.aml.cn)
            self.assertEqual(macho_ipa.derive_aml_bundle_id("moe.low.arc"), "gem.arc.aml")
            self.assertEqual(macho_ipa.derive_aml_bundle_id("moe.low.arc.cn"), "gem.arc.aml.cn")
            self.assertEqual(macho_ipa.derive_aml_bundle_id("com.example.game"), "gem.arc.aml")
            self.assertEqual(macho_ipa.derive_aml_bundle_id("gem.arc.aml"), "gem.arc.aml")
            self.assertEqual(macho_ipa.derive_aml_bundle_id("gem.arc.aml.cn"), "gem.arc.aml.cn")
            with self.assertRaises(ValueError):
                macho_ipa.validate_target_bundle_id("moe.low.arc")
            macho_ipa.validate_target_bundle_id("gem.arc.aml")
            macho_ipa.validate_target_bundle_id("moe.low.arc", allow_official=True)

            # Synthetic IPA end-to-end patch & verify (including default bundle ID rename & nested appex rewrite)
            orig_ipa = tmp / "orig.ipa"
            out_ipa = tmp / "patched-unsigned.ipa"
            exe_bytes = make_synthetic_macho(filetype=macho_ipa.MH_EXECUTE, cryptid=0, add_code_sig=True)
            plist_bytes = plistlib.dumps({
                "CFBundleExecutable": "Arc-mobile",
                "CFBundleIdentifier": "moe.low.arc.test",
                "ALTBundleIdentifier": "moe.low.arc.test",
                "CFBundleShortVersionString": "7.3.1",
                "CFBundleVersion": "1",
            }, fmt=plistlib.FMT_BINARY)
            appex_plist_bytes = plistlib.dumps({
                "CFBundleExecutable": "NotifExt",
                "CFBundleIdentifier": "moe.low.arc.test.notif",
                "WKCompanionAppBundleIdentifier": "moe.low.arc.test",
            }, fmt=plistlib.FMT_BINARY)
            with zipfile.ZipFile(orig_ipa, "w") as zf:
                zf.writestr("Payload/Arc-mobile.app/Info.plist", plist_bytes)
                zf.writestr("Payload/Arc-mobile.app/Arc-mobile", exe_bytes)
                zf.writestr("Payload/Arc-mobile.app/PlugIns/Notif.appex/Info.plist", appex_plist_bytes)
                zf.writestr("Payload/Arc-mobile.app/_CodeSignature/CodeResources", b"stale")
                zf.writestr("Payload/Arc-mobile.app/SC_Info/Arc-mobile.sinf", b"stale")

            rc = macho_ipa.cmd_patch_ipa(orig_ipa, loader, [ext], out_ipa, enable_static_bridge=False)
            self.assertEqual(rc, 0)
            info = macho_ipa.inspect_ipa(out_ipa)
            self.assertEqual(info["bundle_id"], "gem.arc.aml")
            self.assertIn("@rpath/libarkloader.dylib", info["injected_dylibs"])
            self.assertIn("@executable_path/Frameworks", info["rpaths"])
            self.assertEqual(info["frameworks_dylibs"], ["libark_demo_ext.dylib", "libarkloader.dylib"])
            self.assertFalse(info["has_code_signature"])
            self.assertFalse(info["has_sc_info"])
            self.assertTrue(info["file_sharing"])
            self.assertTrue(info["document_browser"])
            self.assertFalse(info["static_bridge"]["present"])
            with zipfile.ZipFile(out_ipa, "r") as zf:
                out_plist = plistlib.loads(zf.read("Payload/Arc-mobile.app/Info.plist"))
                self.assertNotIn("ALTBundleIdentifier", out_plist)
                out_appex = plistlib.loads(zf.read("Payload/Arc-mobile.app/PlugIns/Notif.appex/Info.plist"))
                self.assertEqual(out_appex["CFBundleIdentifier"], "gem.arc.aml.notif")
                self.assertEqual(out_appex["WKCompanionAppBundleIdentifier"], "gem.arc.aml")

            # Verify --keep-bundle-id preserves original identifier and --bundle-id rejects official 'low'
            out_keep_ipa = tmp / "patched-keep-bid.ipa"
            self.assertEqual(
                macho_ipa.cmd_patch_ipa(orig_ipa, loader, [ext], out_keep_ipa, enable_static_bridge=False, keep_bundle_id=True),
                0,
            )
            self.assertEqual(macho_ipa.inspect_ipa(out_keep_ipa)["bundle_id"], "moe.low.arc.test")
            out_bad_ipa = tmp / "patched-bad-bid.ipa"
            self.assertNotEqual(
                macho_ipa.cmd_patch_ipa(orig_ipa, loader, [ext], out_bad_ipa, enable_static_bridge=False, bundle_id="moe.low.arc"),
                0,
            )

            # AOT Static Bridge: ARM64 relocator + Mach-O __ARK_TEXT/__ARK_DATA injection & __LINKEDIT shift
            reloc_plain = macho_ipa.relocate_arm64_insn(0xA9BE4FF4, 0x100004000, 0x100008000)
            self.assertEqual(len(reloc_plain), 2)
            self.assertEqual(reloc_plain[0], 0xA9BE4FF4)
            reloc_b = macho_ipa.relocate_arm64_insn(0x14000010, 0x100004000, 0x100008000)
            self.assertEqual(len(reloc_b), 1)
            reloc_cbz = macho_ipa.relocate_arm64_insn(0xB4000181, 0x100004000, 0x100008000)
            self.assertEqual(len(reloc_cbz), 3)
            self.assertEqual(reloc_cbz[0], 0xB5000041)  # inverted cbnz x1, +8
            reloc_tbz = macho_ipa.relocate_arm64_insn(0x36000108, 0x100004000, 0x100008000)
            self.assertEqual(len(reloc_tbz), 3)
            self.assertEqual(reloc_tbz[0], 0x37000048)  # inverted tbnz w8, #0, +8
            reloc_bne = macho_ipa.relocate_arm64_insn(0x54000081, 0x100004000, 0x100008000)
            self.assertEqual(len(reloc_bne), 3)
            self.assertEqual(reloc_bne[0], 0x54000040)  # inverted b.eq +8

            # Populate synthetic __TEXT code at 0x4000..0x4080 (plain inline, ADRP inline, gate, MOVZ, LDR64)
            exe_mut = bytearray(make_synthetic_macho(
                filetype=macho_ipa.MH_EXECUTE,
                exports=["_main"],
                cryptid=0,
                add_code_sig=True,
            ))
            struct.pack_into("<4I", exe_mut, 0x4000, 0xA9BE4FF4, 0xA9017BFD, 0x910043FD, 0xD65F03C0)
            struct.pack_into("<4I", exe_mut, 0x4020, 0x90000028, 0xD503201F, 0xD503201F, 0xD65F03C0)
            struct.pack_into("<4I", exe_mut, 0x4040, 0x37000088, 0xD503201F, 0xD503201F, 0xD65F03C0)
            struct.pack_into("<I", exe_mut, 0x4060, 0x52800021)  # mov w1, #1
            struct.pack_into("<I", exe_mut, 0x4064, 0xF9400900)  # ldr x0, [x8, #0x10]

            synth_prof = tmp / "synth-ios.profile.json"
            synth_prof.write_text(json.dumps({
                "schema_version": 2,
                "profile_id": "ios-arm64-00112233",
                "platform": "ios-arm64",
                "arch": "arm64",
                "build_id": "00112233445566778899aabbccddeeff",
                "symbols": {
                    "ChartCompile::parse_ast": {"rva": "0x4000", "bytes": bytes(exe_mut[0x4000:0x4010]).hex()},
                    "ScorePolicy::online_eligible": {"rva": "0x4020", "bytes": bytes(exe_mut[0x4020:0x4030]).hex()},
                    "ChartCompile::scenecontrol_gate": {"rva": "0x4040", "bytes": bytes(exe_mut[0x4040:0x4050]).hex()},
                },
                "code_patches": {
                    "ChartCompile.scenecontrol_gate": {
                        "disabled": False,
                        "sites": [{
                            "symbol": "ChartCompile::scenecontrol_gate",
                            "word_offset": 0,
                            "expected_word": "0x37000088",
                            "replacement_word": "0x14000004",
                        }],
                    }
                },
                "data_rvas": {
                    "NativeMenuOffsets.AutoCalAudioIdxWordRva": "0x4060",
                    "NativeMenuOffsets.PerfVisualPagePtrWordRva": "0x4064",
                },
            }), encoding="utf-8")

            orig_aot_ipa = tmp / "orig-aot.ipa"
            out_aot_ipa = tmp / "patched-aot.ipa"
            with zipfile.ZipFile(orig_aot_ipa, "w") as zf:
                zf.writestr("Payload/Arc-mobile.app/Info.plist", plist_bytes)
                zf.writestr("Payload/Arc-mobile.app/Arc-mobile", bytes(exe_mut))
                zf.writestr("Payload/Arc-mobile.app/_CodeSignature/CodeResources", b"stale")

            rc_aot = macho_ipa.cmd_patch_ipa(
                orig_aot_ipa, loader, [ext], out_aot_ipa,
                profile_path=synth_prof, enable_static_bridge=True,
            )
            self.assertEqual(rc_aot, 0)
            aot_info = macho_ipa.inspect_ipa(out_aot_ipa)
            sb = aot_info["static_bridge"]
            self.assertTrue(sb["present"])
            self.assertEqual(sb["version"], 2)
            self.assertEqual(sb["inline_count"], 2)
            self.assertEqual(sb["gate_count"], 1)
            self.assertEqual(sb["imm_count"], 2)
            self.assertEqual(sb["text_vmsize"], 0x4000)
            self.assertEqual(sb["data_vmsize"], 0x4000)

            # Verify shifted __LINKEDIT symtab still decodes exported symbol `_main`
            with zipfile.ZipFile(out_aot_ipa, "r") as zf:
                patched_exe = zf.read("Payload/Arc-mobile.app/Arc-mobile")
            m_info = macho_ipa.inspect_macho(patched_exe)
            self.assertIn("_main", m_info.exports)
            self.assertIn("__ARK_TEXT", m_info.segments)
            self.assertIn("__ARK_DATA", m_info.segments)
            # Double-patching must fail cleanly
            with self.assertRaises(ValueError):
                macho_ipa.inject_static_bridge_into_macho(
                    patched_exe, macho_ipa.load_static_bridge_plan_from_profile(synth_prof)
                )

    def test_elf_aot_bridge_relocates_program_headers(self) -> None:
        from patcher import aot_bridge_emitter as emitter
        from patcher import ark_patcher
        from patcher import elf_aot_bridge as elf

        source = bytearray(0x4000)
        build_id = bytes(range(1, 21))
        ident = b"\x7fELF\x02\x01\x01" + bytes(9)
        elf.ELF_HEADER.pack_into(source, 0, ident, 3, 183, 1, 0, 64, 0, 0, 64, 56, 3, 0, 0, 0)
        note_offset = 64 + 3 * 56
        note = struct.pack("<III4s20s", 4, 20, 3, b"GNU\x00", build_id)
        headers = (
            elf.Segment(elf.PT_PHDR, elf.PF_R, 64, 64, 64, 168, 168, 8),
            elf.Segment(elf.PT_LOAD, elf.PF_R | elf.PF_X, 0, 0, 0, len(source), len(source), 0x4000),
            elf.Segment(elf.PT_NOTE, elf.PF_R, note_offset, note_offset, note_offset, len(note), len(note), 4),
        )
        source[64:note_offset] = b"".join(ph.pack() for ph in headers)
        source[note_offset:note_offset + len(note)] = note
        prologue = struct.pack("<I", 0xD503201F)
        source[0x1000:0x1004] = prologue
        plan = emitter.StaticBridgePlan(
            "test", build_id.hex(), [emitter.StaticInlineSpec("test", 0x1000, prologue)],
        )
        patched = ark_patcher.inject_static_bridge_into_elf(bytes(source), plan)
        inspected = elf.inspect_elf(patched)
        self.assertEqual(inspected.build_id, build_id)
        self.assertEqual(inspected.headers[1:3], list(headers[1:]))
        self.assertEqual(inspected.loads[1].flags, elf.PF_R | elf.PF_X)
        writable = inspected.loads[2]
        self.assertEqual(writable.flags, elf.PF_R | elf.PF_W)
        self.assertEqual(inspected.headers[0].offset, struct.unpack_from("<Q", patched, 32)[0])
        self.assertTrue(writable.covers(inspected.headers[0].vaddr, inspected.headers[0].filesz))
        self.assertIsNotNone(inspected.bridge)
        self.assertEqual(emitter.read_bridge_header(patched[writable.offset:]), (2, 1, 0, 0, build_id))
        with self.assertRaisesRegex(ValueError, "already"):
            elf.inject_static_bridge_into_elf(patched, plan)

        # Verify ELFs with section headers relocate e_shoff past all appended PT_LOADs & PHDRs
        sh_source = bytearray(source)
        orig_shoff = len(sh_source)
        sh_table = bytearray(2 * 64)
        struct.pack_into("<IIQQQQIIQQ", sh_table, 64, 1, 1, 6, 0x1000, 0x1000, 4, 0, 0, 4, 0)
        sh_source.extend(sh_table)
        elf.ELF_HEADER.pack_into(sh_source, 0, ident, 3, 183, 1, 0, 64, orig_shoff, 0, 64, 56, 3, 64, 2, 0)
        sh_patched = ark_patcher.inject_static_bridge_into_elf(bytes(sh_source), plan)
        sh_inspected = elf.inspect_elf(sh_patched)
        new_shoff = struct.unpack_from("<Q", sh_patched, 40)[0]
        self.assertEqual(sh_inspected.shoff, new_shoff)
        self.assertEqual(sh_inspected.shnum, 2)
        self.assertGreater(new_shoff, orig_shoff)
        self.assertTrue(all(ph.offset + ph.filesz <= new_shoff for ph in sh_inspected.loads))
        self.assertLessEqual(
            sh_inspected.headers[0].offset + sh_inspected.headers[0].filesz, new_shoff
        )
        self.assertEqual(sh_patched[new_shoff : new_shoff + len(sh_table)], bytes(sh_table))

        plan.expected_uuid = "00" * 20
        with self.assertRaisesRegex(ValueError, "identity mismatch"):
            elf.inject_static_bridge_into_elf(bytes(source), plan)

    def test_android_manifest_aml_rename_and_release_packager(self) -> None:
        sys.path.insert(0, str(REPO_ROOT / "tools" / "patcher"))
        import android_manifest

        # 1. Default AML package derivation must default to 'gem.arc.aml' (and 'gem.arc.aml.cn' for CN)
        self.assertEqual(android_manifest.derive_aml_package_name("moe.low.arc"), "gem.arc.aml")
        self.assertEqual(android_manifest.derive_aml_package_name("moe.low.arc.cn"), "gem.arc.aml.cn")
        self.assertEqual(android_manifest.derive_aml_package_name("com.example.game"), "gem.arc.aml")
        self.assertEqual(android_manifest.derive_aml_package_name("gem.arc.aml"), "gem.arc.aml")
        self.assertEqual(android_manifest.derive_aml_package_name("gem.arc.aml.cn"), "gem.arc.aml.cn")

        # 2. Target validation rejects official 'low' packages unless explicitly allowed
        with self.assertRaises(ValueError):
            android_manifest.validate_target_package("moe.low.arc")
        with self.assertRaises(ValueError):
            android_manifest.validate_target_package("moe.low.arc.aml")
        android_manifest.validate_target_package("gem.arc.aml")
        android_manifest.validate_target_package("moe.low.arc", allow_official=True)

        # 3. Real ARSC rewrite (moe.low.arc -> gem.arc.aml)
        arsc = bytearray(12 + 288)
        struct.pack_into("<HHI", arsc, 0, 0x0002, 12, len(arsc))
        struct.pack_into("<I", arsc, 8, 1)
        struct.pack_into("<HHI", arsc, 12, 0x0200, 288, 288)
        struct.pack_into("<I", arsc, 20, 0x7F)
        arsc[24 : 24 + len("moe.low.arc") * 2] = "moe.low.arc".encode("utf-16-le")
        patched_arsc, changed = android_manifest.rewrite_arsc_package_name(bytes(arsc), "moe.low.arc", "gem.arc.aml")
        self.assertEqual(changed, 1)
        decoded_pkg = patched_arsc[24 : 24 + 256].decode("utf-16-le").split("\x00", 1)[0]
        self.assertEqual(decoded_pkg, "gem.arc.aml")

        # 4. Community Release Packager Ed25519 sign/verify & compliance self-test
        self._assert_tool_ok("tools/release_packager.py", "--self-test")

    def test_ios_document_types_android_intent_filters_and_manifest_v2_schema(self) -> None:
        import json as _json
        import plistlib

        sys.path.insert(0, str(REPO_ROOT / "tools" / "patcher"))
        import android_manifest
        import macho_ipa
        import validate_schemas

        # 1. iOS Info.plist CFBundleDocumentTypes & UTImportedTypeDeclarations injection + idempotency
        plist: dict = {"CFBundleIdentifier": "moe.low.arc", "CFBundleExecutable": "Arc-mobile"}
        changed1 = macho_ipa.ensure_ios_document_types(plist)
        self.assertTrue(changed1)
        self.assertIs(plist.get("LSSupportsOpeningDocumentsInPlace"), False)
        doc_types = plist.get("CFBundleDocumentTypes", [])
        self.assertTrue(any("com.arkmodloader.amod" in dt.get("LSItemContentTypes", []) for dt in doc_types))
        utis = plist.get("UTImportedTypeDeclarations", [])
        self.assertTrue(any(u.get("UTTypeIdentifier") == "com.arkmodloader.amod" for u in utis))
        # Must round-trip cleanly through plistlib and be idempotent
        roundtrip = plistlib.loads(plistlib.dumps(plist, fmt=plistlib.FMT_BINARY))
        self.assertFalse(macho_ipa.ensure_ios_document_types(roundtrip))

        # 2. Android AXML launcher intent-filter injection for ACTION_SEND / ACTION_VIEW (.amod / .zip)
        # Build minimal synthetic AXML with <manifest package="moe.low.arc"><application><activity><intent-filter><action android:name="android.intent.action.MAIN"/></intent-filter></activity></application></manifest>
        strings = [
            "http://schemas.android.com/apk/res/android",
            "android",
            "manifest",
            "package",
            "moe.low.arc",
            "application",
            "activity",
            "intent-filter",
            "action",
            "name",
            "android.intent.action.MAIN",
        ]
        # String pool chunk (UTF-16)
        encoded = []
        offsets = []
        cur_off = 0
        for s in strings:
            offsets.append(cur_off)
            raw = s.encode("utf-16-le")
            blob = struct.pack("<H", len(s)) + raw + b"\x00\x00"
            encoded.append(blob)
            cur_off += len(blob)
        str_data = b"".join(encoded)
        while len(str_data) % 4 != 0:
            str_data += b"\x00"
        sp_hdr_size = 28
        strings_start = sp_hdr_size + len(strings) * 4
        sp_size = strings_start + len(str_data)
        sp_chunk = (
            struct.pack("<HHIIIIII", 0x0001, sp_hdr_size, sp_size, len(strings), 0, 0, strings_start, 0)
            + b"".join(struct.pack("<I", o) for o in offsets)
            + str_data
        )
        # Resource map chunk (matches string indices; android:name at index 9 -> 0x01010003)
        res_ids = [0] * len(strings)
        res_ids[9] = android_manifest.ATTR_RES_NAME
        rm_size = 8 + len(res_ids) * 4
        rm_chunk = struct.pack("<HHI", 0x0180, 8, rm_size) + b"".join(struct.pack("<I", r) for r in res_ids)

        def start_ns() -> bytes:
            return struct.pack("<HHIIIII", 0x0100, 16, 24, 1, 0xFFFFFFFF, 1, 0)

        def end_ns() -> bytes:
            return struct.pack("<HHIIIII", 0x0101, 16, 24, 1, 0xFFFFFFFF, 1, 0)

        def start_el(name_idx: int, attrs: list[tuple[int, int, int, int, int]]) -> bytes:
            body = struct.pack("<IIHHHHHH", 0xFFFFFFFF, name_idx, 20, 20, len(attrs), 0, 0, 0)
            for ans, aname, araw, dtype, dval in attrs:
                body += struct.pack("<IIIHBBI", ans, aname, araw, 8, 0, dtype, dval)
            return struct.pack("<HHIII", 0x0102, 16, 16 + len(body), 1, 0xFFFFFFFF) + body

        def end_el(name_idx: int) -> bytes:
            return struct.pack("<HHIIIII", 0x0103, 16, 24, 1, 0xFFFFFFFF, 0xFFFFFFFF, name_idx)

        body_chunks = b"".join([
            sp_chunk,
            rm_chunk,
            start_ns(),
            start_el(2, [(0xFFFFFFFF, 3, 4, android_manifest.TYPE_STRING, 4)]),
            start_el(5, []),
            start_el(6, []),
            start_el(7, []),
            start_el(8, [(0, 9, 10, android_manifest.TYPE_STRING, 10)]),
            end_el(8),
            end_el(7),
            end_el(6),
            end_el(5),
            end_el(2),
            end_ns(),
        ])
        axml = struct.pack("<HHI", 0x0003, 8, 8 + len(body_chunks)) + body_chunks
        patched_axml, old_pkg, new_pkg, _, _ = android_manifest.patch_manifest_bytes(
            axml,
            keep_package=True,
            ensure_mod_intent_filters=True,
        )
        self.assertEqual(old_pkg, "moe.low.arc")
        self.assertEqual(new_pkg, "moe.low.arc")
        doc = android_manifest.AxmlDocument.parse(patched_axml)
        self.assertIn("android.intent.action.SEND", doc.pool.strings)
        self.assertIn("android.intent.action.VIEW", doc.pool.strings)
        self.assertIn("application/zip", doc.pool.strings)
        # Re-injecting must be idempotent
        self.assertFalse(doc.inject_mod_intent_filters())

        self.assertFalse(doc.has_uses_permission(android_manifest.MANAGE_EXTERNAL_STORAGE))
        self.assertFalse(doc.has_uses_permission(android_manifest.READ_EXTERNAL_STORAGE))
        self.assertFalse(doc.has_uses_permission(android_manifest.WRITE_EXTERNAL_STORAGE))
        self.assertIsNone(android_manifest.inspect_manifest_bytes(patched_axml)["request_legacy_external_storage"])
        external_axml, _, _, _, install_permission_injected = android_manifest.patch_manifest_bytes(
            patched_axml, keep_package=True, ensure_external_resource_permission=True,
        )
        self.assertFalse(install_permission_injected)
        info = android_manifest.inspect_manifest_bytes(external_axml)
        permissions = info["uses_permissions"]
        self.assertEqual(permissions.count(android_manifest.MANAGE_EXTERNAL_STORAGE), 1)
        self.assertEqual(permissions.count(android_manifest.READ_EXTERNAL_STORAGE), 1)
        self.assertEqual(permissions.count(android_manifest.WRITE_EXTERNAL_STORAGE), 1)
        self.assertIs(info["request_legacy_external_storage"], True)
        repeat_axml, *_ = android_manifest.patch_manifest_bytes(
            external_axml, keep_package=True, ensure_external_resource_permission=True,
        )
        self.assertEqual(repeat_axml, external_axml)

        updater_axml, _, updater_pkg, _, injected = android_manifest.patch_manifest_bytes(
            axml, keep_package=True, ensure_install_permission=True,
        )
        self.assertTrue(injected)
        self.assertEqual(android_manifest.inspect_manifest_bytes(updater_axml)["uses_permissions"].count(
            updater_pkg + android_manifest.INSTALL_CALLBACK_PERMISSION_SUFFIX), 1)
        repeat_updater_axml, *_ = android_manifest.patch_manifest_bytes(
            updater_axml, keep_package=True, ensure_install_permission=True,
        )
        self.assertEqual(repeat_updater_axml, updater_axml)

        # 3. mod.manifest.schema.json validation for declarative `settings` & `incompatibilities`
        schema = _json.loads((REPO_ROOT / "schemas" / "mod.manifest.schema.json").read_text(encoding="utf-8"))
        valid_manifest = {
            "manifest_version": 2,
            "id": "demo.setting_v3",
            "name": "SettingV3 Mod",
            "version": "1.0.0",
            "loader_api": "^1.0.0",
            "incompatibilities": {"demo.conflict": "^1.0.0"},
            "settings": {
                "hdr": {"type": "title", "name": "General"},
                "flag": {"type": "bool", "name": "Enabled", "default": True},
                "limit": {"type": "int", "name": "Limit", "min": 1, "max": 100, "step": 5, "default": 50, "requires_restart": True},
                "mode": {"type": "enum", "name": "Mode", "choices": ["A", "B"], "default": 0},
                "bg": {"type": "file", "name": "Background", "mime": "image/*"},
            },
        }
        self.assertEqual(validate_schemas.validate_instance(valid_manifest, schema), [])

        bad_manifest = dict(valid_manifest)
        bad_manifest["settings"] = {"broken": {"type": "unknown_widget", "name": "Bad"}}
        self.assertTrue(len(validate_schemas.validate_instance(bad_manifest, schema)) > 0)

    def test_wp220_reflect_redline_stdlib_packer_and_theme_atlas(self) -> None:
        import json

        import arkbind_codegen
        import pack_lua_stdlib
        import sprite_atlas

        # 1. Embedded ark_stdlib check & deterministic C++ bundle generation
        self._assert_tool_ok("tools/pack_lua_stdlib.py", "--check")
        with tempfile.TemporaryDirectory() as td:
            out_hpp = pathlib.Path(td) / "lua_stdlib_bundle.hpp"
            out_cpp = pathlib.Path(td) / "lua_stdlib_bundle.cpp"
            count = pack_lua_stdlib.generate_bundle(REPO_ROOT / "runtime" / "lua_stdlib", out_hpp, out_cpp)
            self.assertGreaterEqual(count, 6)
            hpp_txt = out_hpp.read_text(encoding="utf-8")
            cpp_txt = out_cpp.read_text(encoding="utf-8")
            self.assertIn("find_lua_stdlib_module", hpp_txt)
            self.assertIn('"ark_stdlib/ui_components"', cpp_txt)
            self.assertIn('"ark_stdlib/practice_kit"', cpp_txt)

        # 2. ArkBind compile-time reflection security redline (forbidden classes excluded & rejected)
        refl_hdr = (REPO_ROOT / "bindings/generated/reflection_descriptors.generated.hpp").read_text(encoding="utf-8")
        for forbidden in ("Access::Forbidden", "UserData", "ScorePolicy", "HttpClient", "isPackOwned"):
            self.assertNotIn(forbidden, refl_hdr)
        with tempfile.TemporaryDirectory() as td:
            src_dir = pathlib.Path(td)
            for domain in arkbind_codegen.DOMAINS:
                src = (REPO_ROOT / "bindings/arkbind" / f"{domain}.arkbind").read_text(encoding="utf-8")
                if domain == "systems":
                    src = src.replace(
                        'class UserData [rtti("UserData"), reflect(forbidden)]',
                        'class UserData [rtti("UserData"), reflect(ro)]',
                    )
                (src_dir / f"{domain}.arkbind").write_text(src, encoding="utf-8")
            with self.assertRaises(ValueError):
                arkbind_codegen.read_sources(src_dir)

        # 3. Theme spritesheet declaration in examples/ark.theme.gemini_hakimi packs cleanly
        theme_dir = REPO_ROOT / "examples/ark.theme.gemini_hakimi"
        mf = json.loads((theme_dir / "mod.json").read_text(encoding="utf-8"))
        self.assertIn("spritesheets", mf)
        self.assertIn("gemini_ui_atlas", mf["spritesheets"])
        payload = {
            p.relative_to(theme_dir).as_posix(): p.read_bytes()
            for p in (theme_dir / "assets" / "gemini").rglob("*.png")
            if p.is_file()
        }
        res = sprite_atlas.build_mod_spritesheets(mf["id"], mf, payload, auto_scan=False)
        self.assertGreaterEqual(res.atlas_count, 1)
        self.assertEqual(res.packed_frame_count, 7)
        self.assertEqual(res.index_rel_path, "assets/ark.theme.gemini_hakimi/atlases/spritesheets.json")
        self.assertIn("assets/ark.theme.gemini_hakimi/atlases/gemini_ui_atlas_0.plist", res.generated_files)
        self.assertIn("assets/ark.theme.gemini_hakimi/atlases/gemini_ui_atlas_0.png", res.generated_files)
        errs = sprite_atlas.validate_atlas_bundle(
            res.generated_files["assets/ark.theme.gemini_hakimi/atlases/gemini_ui_atlas_0.plist"],
            res.generated_files["assets/ark.theme.gemini_hakimi/atlases/gemini_ui_atlas_0.png"],
            expected_prefix="ark.theme.gemini_hakimi/",
        )
        self.assertEqual(errs, [])


if __name__ == "__main__":
    unittest.main()
