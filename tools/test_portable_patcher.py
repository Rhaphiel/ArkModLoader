from __future__ import annotations

import hashlib
import io
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from amod_packager import ed25519_public_key, ed25519_sign
from patcher import ark_patcher, macho_ipa
from patcher.portable import release_assets, releases, workflow
from patcher.portable.profiles import json_bytes


class PortablePatcherTests(unittest.TestCase):
    def test_no_assets_preserves_injected_ark_configuration(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source, output = root / "source.apk", root / "out.apk"
            loader = root / "libarkloader.so"
            loader.write_bytes(b"loader")
            original = {"assets/": b"", "assets/songs/songlist": b"game data",
                        "assets/ark_profiles/stale.profile.json": b"stale source profile",
                        ark_patcher.APK_SELECTED_PROFILE: b"source profile"}
            injected_profile = "assets/ark_profiles/injected.profile.json"
            with zipfile.ZipFile(source, "w") as archive:
                for name, data in original.items():
                    archive.writestr(name, data)

            for strip_assets in (False, True):
                with self.subTest(strip_assets=strip_assets):
                    ark_patcher.repackage_apk_zip(
                        source, output, {"lib/arm64-v8a/libarkloader.so": loader,
                                         "assets/aml-extra.bin": loader, injected_profile: loader},
                        extra_bytes_map={ark_patcher.APK_SELECTED_PROFILE: b"new profile",
                                         ark_patcher.APK_UPDATER_SETTINGS: b"updater config",
                                         ark_patcher.ICON_PATH: b"new icon"},
                        strip_assets=strip_assets,
                    )
                    with zipfile.ZipFile(output) as archive:
                        self.assertEqual(archive.read("lib/arm64-v8a/libarkloader.so"), b"loader")
                        self.assertEqual(archive.read(ark_patcher.ICON_PATH), b"new icon")
                        self.assertEqual(archive.read(ark_patcher.APK_SELECTED_PROFILE), b"new profile")
                        self.assertEqual(archive.read(ark_patcher.APK_UPDATER_SETTINGS), b"updater config")
                        self.assertEqual(archive.read(injected_profile), b"loader")
                        if strip_assets:
                            self.assertNotIn("assets/", archive.namelist())
                            self.assertNotIn("assets/songs/songlist", archive.namelist())
                            self.assertNotIn("assets/aml-extra.bin", archive.namelist())
                            self.assertNotIn("assets/ark_profiles/stale.profile.json", archive.namelist())
                        else:
                            self.assertEqual(archive.read("assets/songs/songlist"), original["assets/songs/songlist"])
                            self.assertEqual(archive.read("assets/aml-extra.bin"), b"loader")

    def test_android_packaging_options_flow_from_cli_and_portable_workflow(self):
        with patch.object(ark_patcher, "cmd_patch", return_value=0) as cmd_patch:
            cli_args = ["patch", "--apk", "input.apk", "--out", "output.apk", "--loader", "libarkloader.so"]
            self.assertEqual(ark_patcher.main(cli_args), 0)
            self.assertFalse(cmd_patch.call_args.kwargs["strip_assets"])
            self.assertIsNone(cmd_patch.call_args.kwargs["ensure_external_resource_permission"])
            self.assertEqual(ark_patcher.main(cli_args + ["--no-assets", "--external-resource-permission", "on"]), 0)
            self.assertTrue(cmd_patch.call_args.kwargs["strip_assets"])
            self.assertIs(cmd_patch.call_args.kwargs["ensure_external_resource_permission"], True)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            loader = root / "libarkloader.so"
            loader.touch()
            apk = workflow.Apk(root / "input.apk", "org.example.probe", "1", 1, "test-build")
            options = workflow.PatchOptions(apk, root / "output.apk", loader, None, [],
                                            strip_assets=True, external_resource_permission=False)

            def fake_patch(_source, _loader, _mods, output, *_args, **_kwargs):
                output.write_bytes(b"signed APK")
                return 0

            with (patch.object(workflow, "inspect_apk", return_value=apk),
                  patch.object(workflow.Settings, "jdk_root", return_value=None),
                  patch.object(ark_patcher, "find_build_tool", return_value=Path("tool")),
                  patch.object(ark_patcher, "java_tool", return_value="java"),
                  patch.object(ark_patcher, "cmd_patch", side_effect=fake_patch) as cmd_patch):
                self.assertEqual(workflow.patch_package(options, workflow.Settings(android_sdk=tmp), root),
                                 options.output)
            self.assertTrue(cmd_patch.call_args.kwargs["strip_assets"])
            self.assertIs(cmd_patch.call_args.kwargs["ensure_external_resource_permission"], False)
            self.assertEqual(options.output.read_bytes(), b"signed APK")

    def test_release_platform_and_manifest_signature(self):
        repo = "example/ArkModLoader"
        tag = "v3.0.0-alpha"
        base = f"https://github.com/{repo}/releases/download/{tag}"
        api = f"https://api.github.com/repos/{repo}/releases/tags/{tag}"
        source = f"https://github.com/{repo}/releases/tag/{tag}"
        binaries = {name: name.encode() for name in (
            "libarkloader.so", "libark_updater_ext.so", "ark_platform_bridge.dex", "libarkloader.dylib", "game.apk",
        )}
        artifacts = []
        for name, raw in binaries.items():
            if name.endswith(".apk"):
                continue
            ios = name.endswith(".dylib")
            dex = name.endswith(".dex")
            artifacts.append({
                "id": name,
                "platform": "ios" if ios else "android",
                "arch": "any" if dex else "arm64" if ios else "arm64-v8a",
                "layer": "native_ipa" if ios else "native_apk",
                "target_path": "__ARK_PLATFORM_BRIDGE_DEX__" if dex else name,
                "url": f"{base}/{name}", "size": len(raw), "sha256": hashlib.sha256(raw).hexdigest(),
            })
        raw_manifest = json_bytes({"manifest_schema": 1, "version": "3.0.0", "version_code": 30000, "artifacts": artifacts})
        seed = bytes(range(32))
        key = ed25519_public_key(seed).hex()
        signature = ed25519_sign(seed, releases.RELEASE_SIG_DOMAIN + raw_manifest).hex().encode()
        files = {**binaries, releases.MANIFEST: raw_manifest, releases.SIGNATURE: signature}
        responses = {f"{base}/{name}": payload for name, payload in files.items()}
        responses[api] = json_bytes({"tag_name": tag, "assets": [
            {"name": name, "browser_download_url": f"{base}/{name}", "size": len(payload)}
            for name, payload in files.items()
        ]})

        with tempfile.TemporaryDirectory() as tmp, patch.object(releases, "fetch", side_effect=lambda url, *_: responses[url]) as fetch:
            cache = Path(tmp)
            android = releases.download_release(source, "", "android", cache, 5, public_key=key)
            self.assertTrue(android.verified)
            self.assertEqual({component.role for component in android.components}, {"loader", "dex", "extension"})
            self.assertEqual({component.name for component in android.components}, set(binaries) - {"game.apk", "libarkloader.dylib"})
            self.assertNotIn(f"{base}/libarkloader.dylib", [call.args[0] for call in fetch.call_args_list])
            ios = releases.download_release(source, "", "ios", cache, 5, public_key=key, signature=signature)
            self.assertEqual([component.name for component in ios.components], ["libarkloader.dylib"])
            self.assertEqual(ios.components[0].path.read_bytes(), binaries["libarkloader.dylib"])
            with self.assertRaises(ValueError):
                releases.download_release(source, "", "ios", cache, 5, public_key=key, signature=b"00" * 64)

            bundle_name = releases.archive_name("ios")
            digest = hashlib.sha256(binaries["libarkloader.dylib"]).hexdigest()
            bundle = io.BytesIO()
            with zipfile.ZipFile(bundle, "w") as archive:
                archive.writestr("libarkloader.dylib", binaries["libarkloader.dylib"])
                archive.writestr(releases.MANIFEST, raw_manifest)
                archive.writestr(releases.SIGNATURE, signature)
                archive.writestr("components.json", json_bytes({"schema_version": 1, "platform": "ios", "components": [
                    {"name": "libarkloader.dylib", "size": len(binaries["libarkloader.dylib"]), "sha256": digest},
                ]}))
                archive.writestr("../ignored.apk", b"excluded")
            archive_payload = bundle.getvalue()
            responses[api] = json_bytes({"tag_name": tag, "assets": [
                {"name": bundle_name, "size": len(archive_payload), "browser_download_url": f"{base}/{bundle_name}"},
            ]})
            responses[f"{base}/{bundle_name}"] = archive_payload
            for publisher in ("", key):
                bundled = releases.download_release(source, "", "ios", cache, 5, public_key=publisher)
                self.assertEqual([item.name for item in bundled.components], ["libarkloader.dylib"])
                self.assertEqual(bundled.verified, bool(publisher))
            self.assertFalse(any(cache.rglob("*.apk")))

    def test_updater_config_exports_public_material_only(self):
        key = "12" * 32
        config = releases.updater_config("https://example.org/release-manifest.json", key, android_export=True)
        self.assertEqual(set(config), {"manifest_url", "public_key_hex", "android_skip_sign"})
        with self.assertRaises(ValueError):
            releases.parse_public_key(f'{{"seed": "secret", "public_key": "{key}"}}')

    def test_local_release_archive_and_directory_import_eight_extensions(self):
        ext_names = [
            f"libark_{name}_ext.so"
            for name in (
                "updater", "diagnostics",
                "modes", "replay", "live_art", "partners", "story", "world",
            )
        ]
        all_files = {
            "libarkloader.so": b"loader-bytes",
            "ark_platform_bridge.dex": b"dex-bytes",
            **{name: f"ext:{name}".encode() for name in ext_names},
        }
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache = root / "cache"
            zip_path = root / releases.archive_name("android")
            catalog = [
                {"name": name, "size": len(raw), "sha256": hashlib.sha256(raw).hexdigest()}
                for name, raw in all_files.items()
            ]
            with zipfile.ZipFile(zip_path, "w") as archive:
                archive.writestr("components.json", json_bytes({
                    "schema_version": 1, "platform": "android", "version": "2.7.0-beta", "components": catalog,
                }))
                for name, raw in all_files.items():
                    archive.writestr(name, raw)

            loaded = releases.load_local_release_archive(zip_path, "android", cache)
            self.assertEqual(loaded.tag, "2.7.0-beta")
            self.assertFalse(loaded.verified)
            ext_components = [c for c in loaded.components if c.role == "extension"]
            self.assertEqual(len(ext_components), 8)
            self.assertEqual({c.name for c in ext_components}, set(ext_names))
            # Platform mismatch raises a clear error
            with self.assertRaises(ValueError):
                releases.load_local_release_archive(zip_path, "ios", cache)

            # Directory containing only the platform ZIP delegates transparently
            zip_only_dir = root / "zip-only"
            zip_only_dir.mkdir()
            (zip_only_dir / releases.archive_name("android")).write_bytes(zip_path.read_bytes())
            from_zip_dir = releases.load_local_release_directory(zip_only_dir, "android", cache)
            self.assertEqual(len([c for c in from_zip_dir.components if c.role == "extension"]), 8)

            # Directory with loose binaries supports loading all 8 extensions directly
            loose_dir = root / "loose-release"
            loose_dir.mkdir()
            for name, raw in all_files.items():
                (loose_dir / name).write_bytes(raw)
            from_loose = releases.load_local_release_directory(loose_dir, "android", cache)
            self.assertEqual({c.name for c in from_loose.components if c.role == "extension"}, set(ext_names))

            # Plain ZIP without components.json still works for local unsigned import
            plain_zip = root / "custom-bundle.zip"
            with zipfile.ZipFile(plain_zip, "w") as archive:
                for name in ("libarkloader.so", "libark_updater_ext.so", "libark_diagnostics_ext.so"):
                    archive.writestr(f"nested/{name}", all_files[name])
                archive.writestr("../escape.so", b"bad")
            plain_loaded = releases.load_local_release_archive(plain_zip, "android", cache)
            self.assertEqual({c.name for c in plain_loaded.components}, {
                "libarkloader.so", "libark_updater_ext.so", "libark_diagnostics_ext.so",
            })

    def test_first_party_ios_extension_catalog_and_repository_version(self):
        self.assertEqual(len(macho_ipa.FIRST_PARTY_EXTENSION_DYLIBS), 8)
        version = release_assets.repository_version()
        self.assertRegex(version, r"^\d+\.\d+\.\d+(-[A-Za-z0-9.-]+)?$")

    def test_desktop_api_local_release_selective_extension_subset(self):
        import sys
        import types

        fake_webview = types.SimpleNamespace(FileDialog=types.SimpleNamespace(OPEN=1, FOLDER=2, SAVE=3))
        with patch.dict(sys.modules, {"webview": fake_webview}):
            from patcher.portable import app as portable_app

            ext_names = [
                f"libark_{name}_ext.so"
                for name in (
                    "updater", "diagnostics",
                    "modes", "replay", "live_art", "partners", "story", "world",
                )
            ]
            with tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                rel_dir = root / "release-2.7.0"
                rel_dir.mkdir()
                (rel_dir / "libarkloader.so").write_bytes(b"loader")
                (rel_dir / "ark_platform_bridge.dex").write_bytes(b"dex")
                for name in ext_names:
                    (rel_dir / name).write_bytes(name.encode())

                api = portable_app.DesktopAPI(root / "data")
                api._window = types.SimpleNamespace(create_confirmation_dialog=lambda *_a, **_k: True)
                api._package = workflow.Apk(root / "in.apk", "moe.low.arc", "7.3.1", 1, "a" * 40)

                payload = api.import_release_directory(str(rel_dir), {})
                self.assertEqual(len([c for c in payload["components"] if c["role"] == "extension"]), 8)

                chosen = ["libark_updater_ext.so", "libark_modes_ext.so", "libark_diagnostics_ext.so"]
                captured = {}

                def fake_patch_package(options, _settings, _data):
                    captured["loader"] = options.loader.name
                    captured["mods"] = [p.name for p in options.mod_libraries]
                    return options.output

                with patch.object(portable_app, "patch_package", side_effect=fake_patch_package):
                    out = api.patch(
                        {
                            "output": str(root / "out.apk"),
                            "remote_loader": "libarkloader.so",
                            "remote_dex": "auto",
                            "remote_extensions": chosen,
                            "local_extensions": [],
                        },
                        {},
                    )
                self.assertEqual(out, str(root / "out.apk"))
                self.assertEqual(captured["loader"], "libarkloader.so")
                self.assertEqual(captured["mods"], chosen)


if __name__ == "__main__":
    unittest.main()
