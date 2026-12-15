#!/usr/bin/env python3
"""
ArkModLoader Desktop WebView Preview Server (`ark preview-web`).

Zero external dependencies — binds strictly to loopback 127.0.0.1, serves a Mod's
web frontend with the same offline-first CSP and file-extension restrictions as
the on-device Android/iOS WebView sandbox, and injects a desktop mock
`window.arkWeb` bridge plus a collapsible RPC/event inspector panel.

Usage:
  python tools/webview_dev_preview.py examples/ark.webview_demo --entry ui/index.html --port 8765
  python tools/webview_dev_preview.py --self-test
"""

from __future__ import annotations

import argparse
import html
import http.server
import json
import mimetypes
import pathlib
import re
import socketserver
import sys
import tempfile
import threading
import urllib.error
import urllib.parse
import urllib.request
import webbrowser
from typing import Any, Dict, Optional, Sequence, Tuple

BLOCKED_EXTENSIONS = {
    ".lua",
    ".luac",
    ".so",
    ".dylib",
    ".dll",
    ".exe",
    ".dex",
    ".apk",
    ".ipa",
    ".sh",
    ".bat",
    ".ps1",
    ".wasm",
    ".amod",
}

STRICT_OFFLINE_CSP = (
    "default-src 'self' 'unsafe-inline' data: blob:; "
    "script-src 'self' 'unsafe-inline'; "
    "style-src 'self' 'unsafe-inline'; "
    "img-src 'self' data: blob:; "
    "font-src 'self' data:; "
    "media-src 'self' data: blob:; "
    "connect-src 'none'; "
    "object-src 'none'; "
    "frame-src 'none'; "
    "base-uri 'none'; "
    "form-action 'none'"
)


def _guess_mime(path: pathlib.Path) -> str:
    ext = path.suffix.lower()
    overrides = {
        ".html": "text/html; charset=utf-8",
        ".htm": "text/html; charset=utf-8",
        ".css": "text/css; charset=utf-8",
        ".js": "application/javascript; charset=utf-8",
        ".mjs": "application/javascript; charset=utf-8",
        ".json": "application/json; charset=utf-8",
        ".svg": "image/svg+xml",
        ".png": "image/png",
        ".jpg": "image/jpeg",
        ".jpeg": "image/jpeg",
        ".webp": "image/webp",
        ".gif": "image/gif",
        ".woff2": "font/woff2",
        ".woff": "font/woff",
        ".ttf": "font/ttf",
        ".otf": "font/otf",
        ".ogg": "audio/ogg",
        ".wav": "audio/wav",
        ".mp3": "audio/mpeg",
    }
    if ext in overrides:
        return overrides[ext]
    guessed, _ = mimetypes.guess_type(str(path))
    return guessed or "application/octet-stream"


def build_mock_shim_js(
    mod_id: str,
    initial_data: Any,
    mock_responses: Dict[str, Any],
) -> str:
    init_json = json.dumps(initial_data, ensure_ascii=False)
    mocks_json = json.dumps(mock_responses, ensure_ascii=False)
    mod_id_json = json.dumps(mod_id, ensure_ascii=False)
    return f"""(function(){{
  if (window.arkWeb && window.arkWeb.__initialized) return;
  var _listeners = {{}};
  var _logs = [];
  var _mockResponses = Object.assign({{}}, {mocks_json});
  var _safeArea = {{ top: 0.0, bottom: 0.0, left: 0.0, right: 0.0 }};
  window.__arkMockHandlers = window.__arkMockHandlers || {{}};

  function _pushLog(kind, detail) {{
    _logs.unshift({{ time: new Date().toLocaleTimeString(), kind: kind, detail: detail }});
    if (_logs.length > 40) _logs.pop();
    _renderPanel();
  }}

  function _dispatchEvent(ev, payload) {{
    var list = _listeners[ev];
    if (list) list.slice().forEach(function(fn) {{ try {{ fn(payload); }} catch (e) {{ console.error(e); }} }});
    var any = _listeners['*'];
    if (any) any.slice().forEach(function(fn) {{ try {{ fn(ev, payload); }} catch (e) {{ console.error(e); }} }});
  }}

  var api = {{
    __initialized: true,
    __previewMode: true,
    handle: 1,
    initialData: {init_json},
    safeArea: _safeArea,
    invoke: function(method, payload) {{
      var m = String(method || '');
      _pushLog('invoke', m + ' ' + JSON.stringify(payload === undefined ? null : payload));
      return new Promise(function(resolve, reject) {{
        setTimeout(function() {{
          try {{
            if (typeof window.__arkMockHandlers[m] === 'function') {{
              resolve(window.__arkMockHandlers[m](payload));
              return;
            }}
            if (Object.prototype.hasOwnProperty.call(_mockResponses, m)) {{
              resolve(JSON.parse(JSON.stringify(_mockResponses[m])));
              return;
            }}
            resolve({{ ok: true, preview_mock: true, method: m, echo: payload === undefined ? null : payload }});
          }} catch (err) {{
            reject(err);
          }}
        }}, 12);
      }});
    }},
    emit: function(event, payload) {{
      _pushLog('emit', String(event || '') + ' ' + JSON.stringify(payload === undefined ? null : payload));
      return true;
    }},
    on: function(event, fn) {{
      if (typeof fn !== 'function') return function() {{}};
      var k = String(event || '');
      if (!_listeners[k]) _listeners[k] = [];
      _listeners[k].push(fn);
      return function() {{
        var arr = _listeners[k];
        if (!arr) return;
        var idx = arr.indexOf(fn);
        if (idx >= 0) arr.splice(idx, 1);
      }};
    }},
    close: function(reason) {{
      _pushLog('close', String(reason || 'user_close'));
      return true;
    }},
    ready: function() {{
      _pushLog('ready', {mod_id_json});
      return true;
    }}
  }};

  window.__arkWebReceive = function(msg) {{
    if (!msg || typeof msg !== 'object') return;
    if (msg.type === 'event') _dispatchEvent(msg.event, msg.payload);
  }};
  window.arkWeb = Object.freeze(api);

  var _panel = null;
  var _logEl = null;
  function _renderPanel() {{
    if (!_logEl) return;
    _logEl.innerHTML = '';
    _logs.forEach(function(item) {{
      var row = document.createElement('div');
      row.style.cssText = 'padding:3px 0;border-bottom:1px solid rgba(255,255,255,.08);font-family:monospace;font-size:11px;word-break:break-all;';
      row.textContent = '[' + item.time + '] ' + item.kind + ': ' + item.detail;
      _logEl.appendChild(row);
    }});
  }}

  function _mountToolbar() {{
    if (_panel || !document.body) return;
    _panel = document.createElement('div');
    _panel.style.cssText = 'position:fixed;right:12px;bottom:12px;z-index:2147483647;background:rgba(18,15,32,.95);color:#f3f0ff;border:1px solid rgba(157,134,255,.45);border-radius:10px;padding:8px 10px;max-width:340px;font-family:system-ui,sans-serif;font-size:12px;box-shadow:0 8px 24px rgba(0,0,0,.45);';
    var bar = document.createElement('div');
    bar.style.cssText = 'display:flex;align-items:center;gap:6px;justify-content:space-between;';
    var title = document.createElement('strong');
    title.textContent = 'ArkWeb Preview · ' + {mod_id_json};
    title.style.cssText = 'font-size:11px;color:#b8a5ff;';
    var backBtn = document.createElement('button');
    backBtn.textContent = 'Back';
    backBtn.style.cssText = 'background:#2a2346;color:#fff;border:1px solid rgba(157,134,255,.4);border-radius:6px;padding:2px 7px;font-size:11px;cursor:pointer;';
    backBtn.onclick = function() {{ _pushLog('event', 'ark:back'); _dispatchEvent('ark:back', {{}}); }};
    var togBtn = document.createElement('button');
    togBtn.textContent = 'Logs';
    togBtn.style.cssText = 'background:#2a2346;color:#fff;border:1px solid rgba(157,134,255,.4);border-radius:6px;padding:2px 7px;font-size:11px;cursor:pointer;';
    bar.appendChild(title); bar.appendChild(backBtn); bar.appendChild(togBtn);
    _logEl = document.createElement('div');
    _logEl.style.cssText = 'display:none;max-height:180px;overflow:auto;margin-top:6px;padding-top:4px;';
    togBtn.onclick = function() {{
      _logEl.style.display = _logEl.style.display === 'none' ? 'block' : 'none';
      _renderPanel();
    }};
    _panel.appendChild(bar);
    _panel.appendChild(_logEl);
    document.body.appendChild(_panel);
    _renderPanel();
  }}

  if (document.readyState === 'loading') {{
    document.addEventListener('DOMContentLoaded', _mountToolbar);
  }} else {{
    _mountToolbar();
  }}
}})();
"""


def inject_mock_shim_into_html(raw_html: str) -> str:
    tag = '<script src="/_ark/mock-shim.js"></script>'
    match = re.search(r"<head[^>]*>", raw_html, flags=re.IGNORECASE)
    if match:
        pos = match.end()
        return raw_html[:pos] + "\n" + tag + "\n" + raw_html[pos:]
    return tag + "\n" + raw_html


def resolve_confined_file(root: pathlib.Path, url_path: str) -> Tuple[int, Optional[pathlib.Path], str]:
    decoded = urllib.parse.unquote(url_path)
    if "\x00" in decoded:
        return 403, None, "Null byte rejected"
    rel = decoded.lstrip("/")
    if not rel:
        return 404, None, "Empty path"
    parts = [p for p in rel.replace("\\", "/").split("/") if p]
    if any(p in (".", "..") for p in parts):
        return 403, None, "Path traversal blocked"
    candidate = root.joinpath(*parts)
    try:
        resolved_root = root.resolve(strict=True)
        resolved = candidate.resolve(strict=True)
    except OSError:
        return 404, None, "Asset not found"
    try:
        resolved.relative_to(resolved_root)
    except ValueError:
        return 403, None, "Path escapes Mod directory"
    if not resolved.is_file():
        return 404, None, "Not a file"
    if resolved.suffix.lower() in BLOCKED_EXTENSIONS:
        return 403, None, f"Blocked extension in WebView sandbox: {resolved.suffix}"
    return 200, resolved, ""


class _PreviewServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def create_preview_server(
    mod_dir: pathlib.Path,
    *,
    entry: str = "ui/index.html",
    port: int = 8765,
    initial_data: Any = None,
    mock_responses: Optional[Dict[str, Any]] = None,
) -> Tuple[_PreviewServer, str]:
    root = mod_dir.resolve(strict=True)
    if not root.is_dir():
        raise ValueError(f"Mod directory does not exist: {mod_dir}")

    mod_id = root.name
    manifest_path = root / "mod.json"
    if manifest_path.is_file():
        try:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            if isinstance(manifest.get("id"), str) and manifest["id"].strip():
                mod_id = manifest["id"].strip()
        except Exception:
            pass

    mocks: Dict[str, Any] = {}
    auto_mocks = root / "preview.mocks.json"
    if auto_mocks.is_file():
        try:
            loaded = json.loads(auto_mocks.read_text(encoding="utf-8"))
            if isinstance(loaded, dict):
                mocks.update(loaded)
        except Exception:
            pass
    if mock_responses:
        mocks.update(mock_responses)

    shim_bytes = build_mock_shim_js(mod_id, initial_data, mocks).encode("utf-8")
    clean_entry = entry.lstrip("/")

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *args: Any) -> None:
            pass

        def _send_bytes(self, status: int, body: bytes, mime: str) -> None:
            self.send_response(status)
            self.send_header("Content-Type", mime)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Security-Policy", STRICT_OFFLINE_CSP)
            self.send_header("X-Ark-WebView-Preview", "1")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self) -> None:  # noqa: N802
            parsed = urllib.parse.urlsplit(self.path)
            req_path = parsed.path
            if req_path in ("", "/"):
                self.send_response(302)
                self.send_header("Location", "/" + clean_entry)
                self.end_headers()
                return
            if req_path == "/_ark/mock-shim.js":
                self._send_bytes(200, shim_bytes, "application/javascript; charset=utf-8")
                return
            status, file_path, err = resolve_confined_file(root, req_path)
            if status != 200 or file_path is None:
                body = f"<h1>{status}</h1><p>{html.escape(err)}</p>".encode("utf-8")
                self._send_bytes(status, body, "text/html; charset=utf-8")
                return
            raw = file_path.read_bytes()
            mime = _guess_mime(file_path)
            if file_path.suffix.lower() in (".html", ".htm"):
                injected = inject_mock_shim_into_html(raw.decode("utf-8", errors="replace"))
                self._send_bytes(200, injected.encode("utf-8"), mime)
                return
            self._send_bytes(200, raw, mime)

    server = _PreviewServer(("127.0.0.1", port), Handler)
    actual_port = server.server_address[1]
    url = f"http://127.0.0.1:{actual_port}/{clean_entry}"
    return server, url


def run_self_test() -> int:
    with tempfile.TemporaryDirectory(prefix="ark_wv_preview_") as td:
        root = pathlib.Path(td)
        (root / "mod.json").write_text(json.dumps({"id": "demo.preview"}), encoding="utf-8")
        (root / "main.lua").write_text("print('secret')", encoding="utf-8")
        (root / "ui").mkdir()
        (root / "ui" / "index.html").write_text(
            "<!doctype html><html><head><title>Test</title></head><body><h1>Preview</h1></body></html>",
            encoding="utf-8",
        )
        (root / "ui" / "style.css").write_text("body{color:white;}", encoding="utf-8")

        server, url = create_preview_server(
            root,
            entry="ui/index.html",
            port=0,
            initial_data={"theme": "dark"},
            mock_responses={"ping": {"pong": True}},
        )
        t = threading.Thread(target=server.serve_forever, daemon=True)
        t.start()
        try:
            with urllib.request.urlopen(url, timeout=5) as resp:
                assert resp.status == 200
                csp = resp.headers.get("Content-Security-Policy", "")
                assert "connect-src 'none'" in csp
                body = resp.read().decode("utf-8")
                assert "/_ark/mock-shim.js" in body
                assert "<h1>Preview</h1>" in body

            base = url.rsplit("/ui/index.html", 1)[0]
            with urllib.request.urlopen(base + "/_ark/mock-shim.js", timeout=5) as resp:
                assert resp.status == 200
                shim = resp.read().decode("utf-8")
                assert "window.arkWeb" in shim
                assert "demo.preview" in shim
                assert '"pong": true' in shim

            with urllib.request.urlopen(base + "/ui/style.css", timeout=5) as resp:
                assert resp.status == 200
                assert "text/css" in resp.headers.get("Content-Type", "")

            for forbidden in ("/main.lua", "/../outside.txt", "/ui/%2e%2e/main.lua"):
                try:
                    urllib.request.urlopen(base + forbidden, timeout=5)
                    raise AssertionError(f"Expected 403 for {forbidden}")
                except urllib.error.HTTPError as e:
                    assert e.code == 403, f"Expected 403 for {forbidden}, got {e.code}"
        finally:
            server.shutdown()
            server.server_close()
    print("[PASS] webview_dev_preview.py self-test: loopback server, mock shim injection, CSP & sandbox verified")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        prog="ark preview-web",
        description="Serve a Mod's WebView frontend on 127.0.0.1 with an injected mock window.arkWeb bridge.",
    )
    parser.add_argument("mod_dir", nargs="?", type=pathlib.Path, help="Path to the Mod directory")
    parser.add_argument("--entry", default="ui/index.html", help="Entry HTML path relative to mod_dir")
    parser.add_argument("--port", type=int, default=8765, help="Loopback TCP port (default: 8765)")
    parser.add_argument("--initial-data", type=pathlib.Path, help="Optional JSON file for window.arkWeb.initialData")
    parser.add_argument("--initial-data-json", default="", help="Inline JSON string for window.arkWeb.initialData")
    parser.add_argument("--open", action="store_true", help="Open the preview URL in the system browser")
    parser.add_argument("--self-test", action="store_true", help="Run loopback self-test and exit")
    args = parser.parse_args(argv)

    if args.self_test:
        return run_self_test()
    if args.mod_dir is None:
        parser.error("mod_dir is required unless --self-test is given")

    initial_data: Any = None
    if args.initial_data_json:
        initial_data = json.loads(args.initial_data_json)
    elif args.initial_data:
        initial_data = json.loads(args.initial_data.read_text(encoding="utf-8"))

    server, url = create_preview_server(
        args.mod_dir,
        entry=args.entry,
        port=args.port,
        initial_data=initial_data,
    )
    print(f"[ArkWeb Preview] Serving {args.mod_dir.resolve()} at {url}")
    print("[ArkWeb Preview] Offline CSP active (connect-src 'none'). Press Ctrl+C to stop.")
    if args.open:
        webbrowser.open(url)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.shutdown()
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
