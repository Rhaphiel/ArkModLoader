#include "support/test_assert.hpp"
#include "support/test_nodes.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include "ark/core/json.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "host/runtime_host.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "registry_service/registry_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "ui_service/cocos_bridge.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace ark::tests {

void test_local_ipc_loopback_tcp_websocket_and_editor_sync_e2e() {
    using namespace ark::core;
    using namespace ark::bindings;
    using namespace ark::runtime;
    using G = GameplaySeams;

    // 1. Verify ModScanner parses `local_ipc` capability from tests/fixtures/mods/editor_sync_mod/mod.json
    const auto mod_json_path = std::filesystem::exists("tests/fixtures/mods/editor_sync_mod/mod.json")
                                   ? std::filesystem::path("tests/fixtures/mods/editor_sync_mod/mod.json")
                                   : std::filesystem::path("../tests/fixtures/mods/editor_sync_mod/mod.json");
    const auto mod_lua_path = mod_json_path.parent_path() / "main.lua";
    std::ifstream mj_ifs(mod_json_path);
    const std::string mj_text((std::istreambuf_iterator<char>(mj_ifs)), std::istreambuf_iterator<char>());
    auto discovered = ModScanner::parse_manifest_json(mj_text, mod_json_path.parent_path().string());
    ARK_CHECK(discovered.has_value());
    const auto& parsed_manifest = discovered->manifest;
    ARK_CHECK(parsed_manifest.id == "demo.editor_sync");
    ARK_CHECK((parsed_manifest.capabilities & ARK_CAP_LOCAL_IPC) != 0);
    ARK_CHECK((parsed_manifest.capabilities & ARK_CAP_TIMELINE_CONTROL) != 0);

    // 2. Setup live GameplayContext + hot-swap + IpcBridgeService + LuaScriptHost
    auto mock_ops = std::make_unique<MockNodeOps>();
    CocosBridge bridge(std::move(mock_ops));
    OnlineSyncIsolator isolator;
    alignas(16) std::array<uint8_t, G::kGameSceneSizeBytes> scene_buf{};
    alignas(16) std::array<uint8_t, 0x160> game_buf{};
    alignas(16) std::array<uint8_t, 0x120> chart_buf{};
    void* game_p = game_buf.data();
    void* chart_p = chart_buf.data();
    std::memcpy(scene_buf.data() + G::kGameSceneGameModelOffset, &game_p, sizeof(game_p));
    std::memcpy(scene_buf.data() + G::kGameSceneLogicChartOffset, &chart_p, sizeof(chart_p));
    std::memcpy(game_buf.data() + G::kGameLogicChartOffset, &chart_p, sizeof(chart_p));
    float spd0 = 4.5f;
    float fac0 = 4.5f;
    std::memcpy(chart_buf.data() + G::kLogicChartNoteSpeedOffset, &spd0, sizeof(spd0));
    std::memcpy(chart_buf.data() + G::kLogicChartScrollFactorOffset, &fac0, sizeof(fac0));

    const ArkNodeHandle gs_root = bridge.register_scene_root(scene_buf.data(), "GameScene");
    GameplayContext gctx(&bridge, &isolator);
    gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    gctx.attach_game_scene(scene_buf.data(), "sayonarahatsukoi", 2);

    int swap_calls = 0;
    std::string last_aff;
    float last_spd = 0.0f;
    gctx.set_hot_swap_callback([&](void* s, std::string_view aff, float spd, std::string*) -> bool {
        if (s != scene_buf.data()) return false;
        ++swap_calls;
        last_aff = std::string(aff);
        last_spd = spd;
        return true;
    });

    IpcBridgeService ipc;
    RegistryService registry;
    ARK_CHECK(registry.has("service", "ark:ipc"));

    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.gameplay = &gctx;
    sb.ipc = &ipc;
    sb.registry = &registry;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    ark::tests::TestLuaHost lua(std::move(sb));
    lua.dispatch_scene_enter("GameScene", gs_root);

    // 3. Experimental opt-in and local IPC capability are separate checks.
    std::string err;
    ARK_CHECK(lua.execute_script("unregistered_mod", 10, R"LUA(
        local result, message = ark.ipc.start_server(0)
        assert(result == nil and tostring(message):find("experimental API", 1, true))
    )LUA", &err));
    lua.set_mod_experimental_apis("unprivileged_mod", true);
    ARK_CHECK(lua.execute_script("unprivileged_mod", 10, R"LUA(
        local ok, msg = ark.ipc.start_server(0)
        assert(not ok and tostring(msg):find("Permission denied") ~= nil)
        local h, herr = ark.ipc.on_message(function() end)
        assert(h == nil and tostring(herr):find("Permission denied") ~= nil)
    )LUA", &err));
    ARK_CHECK(!ipc.is_running());

    // 4. Apply the editor fixture's manifest before running its entry on an ephemeral port.
    lua.set_mod_capabilities(parsed_manifest.id, parsed_manifest.capabilities);
    lua.set_mod_experimental_apis(parsed_manifest.id, parsed_manifest.allows_experimental_apis());
    ARK_CHECK(lua.execute_script(parsed_manifest.id, 50, "_G.ARK_EDITOR_SYNC_PORT = 0", &err));
    ARK_CHECK(lua.execute_file(parsed_manifest.id, 50, mod_lua_path.string(), &err));
    ARK_CHECK(ipc.is_running());
    const uint16_t port = ipc.bound_port();
    ARK_CHECK(port > 0);

    auto connect_loopback = [port]() {
#ifdef _WIN32
        SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) return s;
        DWORD rcv_ms = 2000;
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_ms), sizeof(rcv_ms));
#else
        int s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s < 0) return s;
        timeval tv{2, 0};
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        if (::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
#ifdef _WIN32
            closesocket(s);
            return INVALID_SOCKET;
#else
            ::close(s);
            return -1;
#endif
        }
        return s;
    };

    auto pump_until_reply = [&](auto sock, size_t min_bytes = 2) -> std::string {
        std::string out;
        char tmp[2048];
        for (int attempt = 0; attempt < 80; ++attempt) {
            ipc.drain_on_main_thread();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            ipc.drain_on_main_thread();
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(sock, &rfds);
            timeval tv{0, 10000};
#ifdef _WIN32
            int r = ::select(0, &rfds, nullptr, nullptr, &tv);
#else
            int r = ::select(sock + 1, &rfds, nullptr, nullptr, &tv);
#endif
            if (r > 0 && FD_ISSET(sock, &rfds)) {
                int n = static_cast<int>(::recv(sock, tmp, sizeof(tmp), 0));
                if (n > 0) {
                    out.append(tmp, static_cast<size_t>(n));
                    if (out.size() >= min_bytes) break;
                }
            }
        }
        return out;
    };

    // 5. Raw TCP newline-JSON client E2E: unauthenticated legacy frames MUST be rejected (-32004),
    //    then after ark.handshake with session token, ping/snapshot/add_tap/set_scroll_speed/apply_aff work!
    auto tcp_sock = connect_loopback();
#ifdef _WIN32
    ARK_CHECK(tcp_sock != INVALID_SOCKET);
#else
    ARK_CHECK(tcp_sock >= 0);
#endif

    auto send_json_line = [&](const std::string& line) -> std::string {
        std::string wire = line + "\n";
        ::send(tcp_sock, wire.data(), static_cast<int>(wire.size()), 0);
        return pump_until_reply(tcp_sock, 4);
    };

    const std::string r_unauth = send_json_line(R"({"cmd":"ping"})");
    ARK_CHECK(r_unauth.find("-32004") != std::string::npos || r_unauth.find("Unauthorized") != std::string::npos);

    const std::string session_tok = ipc.pairing_token();
    ARK_CHECK(session_tok.size() == 64u);
    const std::string r_hs = send_json_line(
        R"({"jsonrpc":"2.0","id":1,"method":"ark.handshake","params":{"protocol_version":"1.0","token":")" +
        session_tok + R"("}})");
    ARK_CHECK(r_hs.find("\"authenticated\":true") != std::string::npos);

    const std::string r_ping = send_json_line(R"({"cmd":"ping"})");
    ARK_CHECK(r_ping.find("\"ok\":true") != std::string::npos);
    ARK_CHECK(r_ping.find("\"pong\":true") != std::string::npos);

    const std::string r_snap = send_json_line(R"({"cmd":"snapshot"})");
    ARK_CHECK(r_snap.find("\"scene\":\"GameScene\"") != std::string::npos);
    ARK_CHECK(r_snap.find("\"revision\":1") != std::string::npos);
    ARK_CHECK(r_snap.find("\"hot_rebuild\":true") != std::string::npos);

    const std::string r_tap = send_json_line(R"({"cmd":"add_tap","time_ms":2400,"lane":3,"expected_revision":1})");
    ARK_CHECK(r_tap.find("\"ok\":true") != std::string::npos);
    ARK_CHECK(r_tap.find("\"revision\":2") != std::string::npos);

    const std::string r_spd = send_json_line(R"({"cmd":"set_scroll_speed","speed":5.2})");
    ARK_CHECK(r_spd.find("\"ok\":true") != std::string::npos);
    ARK_CHECK(r_spd.find("\"revision\":3") != std::string::npos);

    const std::string r_aff = send_json_line(R"({"cmd":"apply_aff","aff":"AudioOffset:0\n-\ntiming(0,195.00,4.00);\n(800,2);\n"})");
    ARK_CHECK(r_aff.find("\"ok\":true") != std::string::npos);
    ARK_CHECK(r_aff.find("\"revision\":4") != std::string::npos);
    ARK_CHECK(swap_calls == 3);
    ARK_CHECK(std::fabs(last_spd - 5.2f) < 1e-4f);
    ARK_CHECK(last_aff.find("timing(0,195.00,4.00);") != std::string::npos);
    ARK_CHECK(last_aff.find("(800,2);") != std::string::npos);

    // 6a. Cross-origin browser WebSocket upgrade MUST be rejected with 403 Forbidden!
    {
        auto evil_ws = connect_loopback();
#ifdef _WIN32
        ARK_CHECK(evil_ws != INVALID_SOCKET);
#else
        ARK_CHECK(evil_ws >= 0);
#endif
        const std::string evil_req =
            "GET / HTTP/1.1\r\n"
            "Host: 127.0.0.1\r\n"
            "Origin: https://evil.example\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n";
        ::send(evil_ws, evil_req.data(), static_cast<int>(evil_req.size()), 0);
        const std::string evil_hdr = pump_until_reply(evil_ws, 16);
        ARK_CHECK(evil_hdr.find("403 Forbidden") != std::string::npos);
#ifdef _WIN32
        closesocket(evil_ws);
#else
        ::close(evil_ws);
#endif
    }

    // 6b. RFC 6455 WebSocket client E2E on the SAME loopback port!
    auto ws_sock = connect_loopback();
#ifdef _WIN32
    ARK_CHECK(ws_sock != INVALID_SOCKET);
#else
    ARK_CHECK(ws_sock >= 0);
#endif
    const std::string ws_req =
        "GET / HTTP/1.1\r\n"
        "Host: 127.0.0.1\r\n"
        "Origin: http://127.0.0.1:8080\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    ::send(ws_sock, ws_req.data(), static_cast<int>(ws_req.size()), 0);
    const std::string ws_hdr = pump_until_reply(ws_sock, 40);
    ARK_CHECK(ws_hdr.find("101 Switching Protocols") != std::string::npos);
    ARK_CHECK(ws_hdr.find("s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") != std::string::npos);

    auto send_ws_text = [&](const std::string& body) -> std::string {
        const uint8_t mask[4] = {0x37, 0xFA, 0x21, 0x3D};
        std::string frame;
        frame.push_back(static_cast<char>(0x81)); // FIN + Text
        if (body.size() < 126u) {
            frame.push_back(static_cast<char>(0x80 | body.size()));
        } else {
            frame.push_back(static_cast<char>(0x80 | 126u));
            frame.push_back(static_cast<char>((body.size() >> 8) & 0xFFu));
            frame.push_back(static_cast<char>(body.size() & 0xFFu));
        }
        frame.append(reinterpret_cast<const char*>(mask), 4);
        for (size_t i = 0; i < body.size(); ++i) {
            frame.push_back(static_cast<char>(static_cast<uint8_t>(body[i]) ^ mask[i & 3u]));
        }
        ::send(ws_sock, frame.data(), static_cast<int>(frame.size()), 0);
        return pump_until_reply(ws_sock, 4);
    };

    const std::string ws_hs_reply = send_ws_text(
        R"({"jsonrpc":"2.0","id":2,"method":"ark.handshake","params":{"protocol_version":"1.0","token":")" +
        session_tok + R"("}})");
    ARK_CHECK(ws_hs_reply.find("\"authenticated\":true") != std::string::npos);

    const std::string ws_reply = send_ws_text(R"({"cmd":"ping"})");
    ARK_CHECK(ws_reply.size() >= 2 && static_cast<uint8_t>(ws_reply[0]) == 0x81u);
    ARK_CHECK(ws_reply.find("\"pong\":true") != std::string::npos);

#ifdef _WIN32
    closesocket(tcp_sock);
    closesocket(ws_sock);
#else
    ::close(tcp_sock);
    ::close(ws_sock);
#endif

    // 7. Unloading owning mod MUST cleanly stop the loopback server & remove subscriptions!
    ipc.unregister_mod(parsed_manifest.id);
    ARK_CHECK(!ipc.is_running());
    ARK_CHECK(ipc.bound_port() == 0);

    lua.dispatch_scene_exit("GameScene", gs_root);
    gctx.detach_game_scene(scene_buf.data());
    bridge.cleanup_scene(scene_buf.data(), false);
}

// -----------------------------------------------------------------------------
// M8.10: IPC Protocol v1 (JSON-RPC 2.0), Sandboxed Lua REPL & Lua DAP E2E
// -----------------------------------------------------------------------------
void test_ipc_jsonrpc_v1_repl_and_lua_dap() {
    using namespace ark::core;
    using namespace ark::runtime;

    IpcBridgeService ipc;
    ark::tests::TestLuaBindings sb;
    sb.ipc = &ipc;
    ark::tests::TestLuaHost lua(std::move(sb));
    ipc.bind_script_host(&lua);

    std::string err;
    lua.set_mod_capabilities("mod.rpc_demo", ARK_CAP_LOCAL_IPC);
    lua.set_mod_experimental_apis("mod.rpc_demo", true);
    ARK_CHECK(lua.execute_script(
        "mod.rpc_demo", 10,
        R"LUA(
            assert(ark.ipc.protocol_version() == "1.0")
            local ok, port_or_err = ark.ipc.start_server(0)
            assert(ok and port_or_err > 0, tostring(port_or_err))

            -- Legacy non-JSON-RPC messages still reach on_message!
            ark.ipc.on_message(function(cid, payload)
                if payload:find('"cmd":"legacy_ping"') then
                    ark.ipc.send(cid, '{"ok":true,"legacy":true}')
                end
            end)

            -- Reserved namespaces must be rejected
            local bad_ok = ark.ipc.register_rpc("ark.hijack", function() return 1 end)
            assert(not bad_ok)

            -- Register custom mod-scoped JSON-RPC method
            local reg_ok, reg_err = ark.ipc.register_rpc("demo.add", function(params, cid)
                return { sum = (params.a or 0) + (params.b or 0), cid = cid }
            end)
            assert(reg_ok, tostring(reg_err))

            -- Function to exercise Lua DAP breakpoint + local variable capture
            local function compute_secret(x)
                local doubled = x * 2
                local label = "val_" .. tostring(doubled)
                return doubled + 1, label
            end

            ark.events.on_frame(function(dt)
                compute_secret(21)
            end)
        )LUA",
        &err));
    ARK_CHECK(ipc.is_running());
    const uint16_t port = ipc.bound_port();
    ARK_CHECK(port > 0);

    // Connect loopback TCP client
#ifdef _WIN32
    SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ARK_CHECK(sock != INVALID_SOCKET);
    DWORD rcv_ms = 2000;
    ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_ms), sizeof(rcv_ms));
#else
    int sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ARK_CHECK(sock >= 0);
    timeval tv{2, 0};
    ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    ARK_CHECK(::connect(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);

    std::string rx_buf;
    auto read_json_line = [&]() -> json::JsonVal {
        char tmp[4096];
        for (int attempt = 0; attempt < 120; ++attempt) {
            const size_t nl = rx_buf.find('\n');
            if (nl != std::string::npos) {
                std::string line = rx_buf.substr(0, nl);
                rx_buf.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (auto v = json::parse(line); v.has_value()) return *v;
            }
            ipc.drain_on_main_thread();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            ipc.drain_on_main_thread();
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(sock, &rfds);
            timeval stv{0, 10000};
#ifdef _WIN32
            int r = ::select(0, &rfds, nullptr, nullptr, &stv);
#else
            int r = ::select(sock + 1, &rfds, nullptr, nullptr, &stv);
#endif
            if (r > 0 && FD_ISSET(sock, &rfds)) {
                int n = static_cast<int>(::recv(sock, tmp, sizeof(tmp), 0));
                if (n > 0) rx_buf.append(tmp, static_cast<size_t>(n));
            }
        }
        return json::JsonVal{nullptr};
    };

    auto rpc_call = [&](int id, const std::string& method, const std::string& params_json) -> json::JsonVal {
        std::string wire = R"({"jsonrpc":"2.0","id":)" + std::to_string(id) +
                           R"(,"method":")" + method + R"(","params":)" + params_json + "}\n";
        ::send(sock, wire.data(), static_cast<int>(wire.size()), 0);
        for (int skip = 0; skip < 8; ++skip) {
            json::JsonVal msg = read_json_line();
            if (msg.is_obj() && msg.find("id") != nullptr) return msg;
        }
        return json::JsonVal{nullptr};
    };

    // 1. Handshake version negotiation + M9.10 session pairing authentication & developer mode
    ipc.set_developer_mode(true);
    const std::string session_token = ipc.pairing_token();
    ARK_CHECK(session_token.size() == 64u);
    {
        // Unauthenticated requests & missing token must be rejected fail-closed (-32004)
        const auto unauth = rpc_call(100, "ark.ping", "{}");
        ARK_CHECK(unauth.is_obj() && unauth.find("error") != nullptr);
        ARK_CHECK(unauth.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrUnauthorized);

        const auto ok_hs = rpc_call(
            1, "ark.handshake",
            R"({"client_name":"ctest","protocol_version":"1.0","token":")" + session_token + R"("})");
        ARK_CHECK(ok_hs.is_obj() && ok_hs.find("result") != nullptr);
        ARK_CHECK(ok_hs.find("result")->find("protocol")->as_str() == "ark-ipc/1.0");
        ARK_CHECK(ok_hs.find("result")->find("authenticated")->as_bool(false));
        ARK_CHECK(ok_hs.find("result")->find("capabilities")->find("dap")->as_bool(false));

        const auto bad_hs = rpc_call(
            2, "ark.handshake",
            R"({"protocol_version":"2.0","token":")" + session_token + R"("})");
        ARK_CHECK(bad_hs.is_obj() && bad_hs.find("error") != nullptr);
        ARK_CHECK(bad_hs.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrUnsupportedVersion);
    }

    // 2. Sandboxed Lua REPL (`ark.eval`) + sandbox isolation check (cannot mutate read-only `ark`)
    {
        const auto ev1 = rpc_call(3, "ark.eval", R"({"code":"6 * 7","mod_id":"ark.repl"})");
        ARK_CHECK(ev1.find("result") != nullptr);
        ARK_CHECK(ev1.find("result")->find("result")->as_str() == "42");
        ARK_CHECK(ev1.find("result")->find("type")->as_str() == "number");

        const auto ev_err = rpc_call(4, "ark.eval", R"({"code":"ark.evil = 1","mod_id":"ark.repl","expression":false})");
        ARK_CHECK(ev_err.find("error") != nullptr);
        ARK_CHECK(ev_err.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrEvalFailed);
    }

    // 3. Custom Lua RPC (`demo.add`) + Legacy raw message coexistence
    {
        const auto add_res = rpc_call(5, "demo.add", R"({"a":19,"b":23})");
        ARK_CHECK(add_res.find("result") != nullptr);
        ARK_CHECK(add_res.find("result")->find("sum")->as_int() == 42);

        const std::string legacy_wire = R"({"cmd":"legacy_ping"})" "\n";
        ::send(sock, legacy_wire.data(), static_cast<int>(legacy_wire.size()), 0);
        const auto leg = read_json_line();
        ARK_CHECK(leg.is_obj() && leg.find("legacy") != nullptr && leg.find("legacy")->as_bool(false));
    }

    // 4. Lua DAP: setBreakpoints -> dispatch_frame hits breakpoint -> dap.stopped notification
    //    -> stackTrace + variables + dap.evaluate (local variable lookup) + ark.metrics
    {
        // Line 27 inside mod.rpc_demo script: `return doubled + 1, label`
        const auto bp = rpc_call(6, "dap.setBreakpoints", R"({"source":{"name":"mod.rpc_demo"},"lines":[27]})");
        ARK_CHECK(bp.find("result") != nullptr);
        const auto* bp_arr = bp.find("result")->find("breakpoints")->as_arr();
        ARK_CHECK(bp_arr && bp_arr->size() == 1 && (*bp_arr)[0].find("verified")->as_bool(false));

        lua.dispatch_frame(0.016f);

        // Expect `dap.stopped` JSON-RPC notification pushed to the client!
        const auto stopped = read_json_line();
        ARK_CHECK(stopped.is_obj() && stopped.find("method") != nullptr);
        ARK_CHECK(stopped.find("method")->as_str() == "dap.stopped");
        ARK_CHECK(stopped.find("params")->find("reason")->as_str() == "breakpoint");
        ARK_CHECK(stopped.find("params")->find("line")->as_int() == 27);

        const auto st = rpc_call(7, "dap.stackTrace", "{}");
        const auto* frames = st.find("result")->find("stackFrames")->as_arr();
        ARK_CHECK(frames && frames->size() >= 2);
        ARK_CHECK((*frames)[0].find("name")->as_str() == "compute_secret");
        ARK_CHECK((*frames)[0].find("line")->as_int() == 27);

        const auto vars = rpc_call(8, "dap.variables", R"({"variablesReference":1})");
        const auto* var_arr = vars.find("result")->find("variables")->as_arr();
        ARK_CHECK(var_arr && var_arr->size() >= 3);
        bool saw_doubled = false;
        bool saw_label = false;
        for (const auto& v : *var_arr) {
            if (v.find("name")->as_str() == "doubled" && v.find("value")->as_str() == "42") saw_doubled = true;
            if (v.find("name")->as_str() == "label" && v.find("value")->as_str() == "val_42") saw_label = true;
        }
        ARK_CHECK(saw_doubled && saw_label);

        const auto eval_local = rpc_call(9, "dap.evaluate", R"({"expression":"label"})");
        ARK_CHECK(eval_local.find("result")->find("result")->as_str() == "val_42");

        const auto met = rpc_call(10, "ark.metrics", "{}");
        ARK_CHECK(met.find("result")->find("vm_memory_bytes")->as_int() > 0);
        ARK_CHECK(met.find("result")->find("mods")->as_arr()->size() >= 2);

        const auto disc = rpc_call(11, "dap.disconnect", "{}");
        ARK_CHECK(disc.find("result")->find("disconnected")->as_bool(false));
    }

#ifdef _WIN32
    closesocket(sock);
#else
    ::close(sock);
#endif

    // Unregistering mod cleans up its custom RPC, stops its server, and wipes the pairing session
    ipc.unregister_mod("mod.rpc_demo");
    ARK_CHECK(!ipc.is_running());
    ARK_CHECK(ipc.pairing_token().empty());
    ipc.rpc_router().set_session_token("reauth-test-token");
    const std::string hs_after = ipc.rpc_router().process_request_json(
        1, R"({"jsonrpc":"2.0","id":98,"method":"ark.handshake","params":{"protocol_version":"1.0","token":"reauth-test-token"}})");
    ARK_CHECK(hs_after.find("\"authenticated\":true") != std::string::npos);
    const std::string after_unload = ipc.rpc_router().process_request_json(
        1, R"({"jsonrpc":"2.0","id":99,"method":"demo.add","params":{"a":1,"b":2}})");
    ARK_CHECK(after_unload.find("-32601") != std::string::npos);

    ipc.bind_script_host(nullptr);
}

// -----------------------------------------------------------------------------
// IPC Session Pairing Authentication, 0600 Token File & Dev-Scope Isolation
// -----------------------------------------------------------------------------
void test_ipc_session_pairing_auth_and_dev_scope() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const auto now_ns = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_m9_10_ipc_pairing_" + std::to_string(now_ns));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    RuntimeHostConfig cfg;
    cfg.platform = "host-test";
    cfg.arch = "x86_64";
    cfg.base_files_dir = tmp.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<NullHookBackend>();
    cfg.logger = std::make_unique<ConsoleLogger>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(tmp, true);
    cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
        return std::make_unique<MockNodeOps>();
    };

    RuntimeHost host;
    ARK_CHECK(host.start(std::move(cfg)).error.empty());

    auto* lua = host.lua_host();
    auto* ipc = lua ? lua->service<IpcBridgeService>() : nullptr;
    ARK_CHECK(ipc != nullptr && lua != nullptr);

    const fs::path expected_tok_file = tmp / "ipc_pairing_token.txt";
    ARK_CHECK(!fs::exists(expected_tok_file));

    lua->set_mod_capabilities("mod.dev_a", ARK_CAP_LOCAL_IPC);
    lua->set_mod_experimental_apis("mod.dev_a", true);
    lua->set_mod_capabilities("mod.victim_b", ARK_CAP_LOCAL_IPC);
    lua->set_mod_experimental_apis("mod.victim_b", true);
    lua->set_mod_experimental_apis("ark.mod_manager", true);

    std::string err;
    ARK_CHECK(lua->execute_script(
        "mod.victim_b", 20,
        R"LUA(
            SECRET_VAL = "victim_secret_99"
            local function victim_tick()
                local hidden = SECRET_VAL
                return hidden
            end
            ark.events.on_frame(function() victim_tick() end)
        )LUA",
        &err));

    ARK_CHECK(lua->execute_script(
        "mod.dev_a", 10,
        R"LUA(
            DEV_A_VAL = 1234
            local ok, port_or_err = ark.ipc.start_server(0)
            assert(ok and port_or_err > 0, tostring(port_or_err))
            local r_ok, r_err = ark.ipc.register_rpc("dev.echo", function(p)
                return { echoed = p.msg or "" }
            end)
            assert(r_ok, tostring(r_err))

            local function dev_step(n)
                local doubled = n * 2
                return doubled
            end
            ark.events.on_frame(function() dev_step(33) end)
        )LUA",
        &err));

    ARK_CHECK(ipc->is_running());
    const uint16_t port = ipc->bound_port();
    ARK_CHECK(port > 0);

    // 1. Pairing token generated (64 hex chars) & persisted in app-private dir
    const std::string token1 = ipc->pairing_token();
    ARK_CHECK(token1.size() == 64u);
    ARK_CHECK(fs::is_regular_file(expected_tok_file));
    {
        std::ifstream ifs(expected_tok_file);
        std::string on_disk;
        std::getline(ifs, on_disk);
        if (!on_disk.empty() && on_disk.back() == '\r') on_disk.pop_back();
        ARK_CHECK(on_disk == token1);
    }

    // 2. Privilege isolation on pairing token & developer controls in Lua:
    //    - mod.victim_b (even with local_ipc!) MUST be denied pairing_info/rotate/dev_mode/scope
    //    - mod.dev_a (owner) CAN read pairing_info, CANNOT escalate scope to mod.victim_b
    //    - ark.mod_manager CAN read pairing_info, CANNOT add itself to dev scope
    ARK_CHECK(lua->execute_script(
        "mod.victim_b", 20,
        R"LUA(
            local info, e1 = ark.ipc.pairing_info()
            assert(info == nil and type(e1) == "string" and e1:find("Permission denied", 1, true))
            local rot, e2 = ark.ipc.rotate_token()
            assert(rot == nil and type(e2) == "string")
            local d_ok, e3 = ark.ipc.set_developer_mode(true)
            assert(d_ok == false and type(e3) == "string")
            local s_ok, e4 = ark.ipc.set_dev_mod_scope({"mod.victim_b"})
            assert(s_ok == false and type(e4) == "string")
        )LUA",
        &err));

    ARK_CHECK(lua->execute_script(
        "mod.dev_a", 10,
        R"LUA(
            local info = assert(ark.ipc.pairing_info())
            assert(info.running == true and info.developer_mode == false)
            assert(#info.token == 64)
            local esc_ok, esc_err = ark.ipc.set_dev_mod_scope({"mod.dev_a", "mod.victim_b"})
            assert(esc_ok == false and type(esc_err) == "string")
        )LUA",
        &err));

    ARK_CHECK(lua->execute_script(
        "ark.mod_manager", -1000,
        R"LUA(
            local info = assert(ark.ipc.pairing_info())
            assert(info.running == true and #info.token == 64 and #info.token_short >= 12)
            assert(info.token_file:find("ipc_pairing_token.txt", 1, true) ~= nil)
            local self_ok, self_err = ark.ipc.set_dev_mod_scope({"ark.mod_manager"})
            assert(self_ok == false and type(self_err) == "string")
        )LUA",
        &err));

    // Helper for loopback TCP client
    auto open_client = [port]() {
#ifdef _WIN32
        SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) return INVALID_SOCKET;
        DWORD rcv_ms = 2000;
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_ms), sizeof(rcv_ms));
#else
        int s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s < 0) return -1;
        timeval tv{2, 0};
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        if (::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
#ifdef _WIN32
            closesocket(s);
            return INVALID_SOCKET;
#else
            ::close(s);
            return -1;
#endif
        }
        return s;
    };

    auto close_client = [](auto s) {
#ifdef _WIN32
        closesocket(s);
#else
        ::close(s);
#endif
    };

    auto sock1 = open_client();
    auto sock2 = open_client(); // stays unauthenticated to verify zero dap.stopped leaks!
#ifdef _WIN32
    ARK_CHECK(sock1 != INVALID_SOCKET && sock2 != INVALID_SOCKET);
#else
    ARK_CHECK(sock1 >= 0 && sock2 >= 0);
#endif
    std::string rx1;

    auto read_json_line_from = [&](auto sock, std::string& rx, int max_attempts = 100) -> json::JsonVal {
        char tmp_buf[4096];
        for (int attempt = 0; attempt < max_attempts; ++attempt) {
            const size_t nl = rx.find('\n');
            if (nl != std::string::npos) {
                std::string line = rx.substr(0, nl);
                rx.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (auto v = json::parse(line); v.has_value()) return *v;
            }
            ipc->drain_on_main_thread();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            ipc->drain_on_main_thread();
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(sock, &rfds);
            timeval stv{0, 10000};
#ifdef _WIN32
            int r = ::select(0, &rfds, nullptr, nullptr, &stv);
#else
            int r = ::select(sock + 1, &rfds, nullptr, nullptr, &stv);
#endif
            if (r > 0 && FD_ISSET(sock, &rfds)) {
                int n = static_cast<int>(::recv(sock, tmp_buf, sizeof(tmp_buf), 0));
                if (n > 0) rx.append(tmp_buf, static_cast<size_t>(n));
            }
        }
        return json::JsonVal{nullptr};
    };

    auto rpc_call = [&](auto sock, std::string& rx, int id,
                        const std::string& method, const std::string& params_json) -> json::JsonVal {
        const std::string wire = R"({"jsonrpc":"2.0","id":)" + std::to_string(id) +
                                 R"(,"method":")" + method + R"(","params":)" + params_json + "}\n";
        ::send(sock, wire.data(), static_cast<int>(wire.size()), 0);
        for (int skip = 0; skip < 8; ++skip) {
            json::JsonVal msg = read_json_line_from(sock, rx);
            if (msg.is_obj() && msg.find("id") != nullptr) return msg;
        }
        return json::JsonVal{nullptr};
    };

    // 3. Unauthenticated client rejected fail-closed (-32004) across all RPCs
    for (const auto& m : std::vector<std::string>{"ark.ping", "ark.metrics", "ark.eval", "dap.threads", "dev.echo"}) {
        const auto resp = rpc_call(sock1, rx1, 10, m, "{}");
        ARK_CHECK(resp.is_obj() && resp.find("error") != nullptr);
        ARK_CHECK(resp.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrUnauthorized);
    }
    // Missing or wrong pairing token rejected (-32004)
    {
        const auto no_tok = rpc_call(sock1, rx1, 11, "ark.handshake", R"({"protocol_version":"1.0"})");
        ARK_CHECK(no_tok.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrUnauthorized);

        const auto bad_tok = rpc_call(
            sock1, rx1, 12, "ark.handshake",
            R"({"protocol_version":"1.0","token":"0000000000000000000000000000000000000000000000000000000000000000"})");
        ARK_CHECK(bad_tok.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrUnauthorized);
    }
    // Requesting unauthorized mod_scope in handshake rejected (-32005)
    {
        const auto bad_scope = rpc_call(
            sock1, rx1, 13, "ark.handshake",
            R"({"protocol_version":"1.0","token":")" + token1 + R"(","mod_scope":["mod.victim_b"]})");
        ARK_CHECK(bad_scope.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrForbidden);
    }

    // 4. Valid handshake succeeds; developer_mode defaults to OFF (ark.eval & dap.* forbidden -32005)
    {
        const auto hs = rpc_call(
            sock1, rx1, 14, "ark.handshake",
            R"({"client_name":"m9_10","protocol_version":"1.0","token":")" + token1 + R"("})");
        ARK_CHECK(hs.find("result") != nullptr);
        ARK_CHECK(hs.find("result")->find("authenticated")->as_bool(false));
        ARK_CHECK(!hs.find("result")->find("developer_mode")->as_bool(true));
        ARK_CHECK(!hs.find("result")->find("capabilities")->find("repl")->as_bool(true));
        ARK_CHECK(!hs.find("result")->find("capabilities")->find("dap")->as_bool(true));
        ARK_CHECK(ipc->authenticated_client_count() == 1u);

        const auto ping = rpc_call(sock1, rx1, 15, "ark.ping", "{}");
        ARK_CHECK(ping.find("result")->find("pong")->as_bool(false));
        const auto echo = rpc_call(sock1, rx1, 16, "dev.echo", R"({"msg":"hello"})");
        ARK_CHECK(echo.find("result")->find("echoed")->as_str() == "hello");

        const auto eval_blocked = rpc_call(sock1, rx1, 17, "ark.eval", R"({"code":"1+1","mod_id":"ark.repl"})");
        ARK_CHECK(eval_blocked.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrForbidden);
        const auto dap_blocked = rpc_call(sock1, rx1, 18, "dap.threads", "{}");
        ARK_CHECK(dap_blocked.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrForbidden);
        const auto inspector_blocked = rpc_call(sock1, rx1, 19, "ui.dump_tree", R"({"mod_id":"mod.dev_a"})");
        ARK_CHECK(inspector_blocked.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrForbidden);
    }

    // 5. Enable developer mode -> in-scope eval & DAP succeed; cross-mod sandbox escape blocked!
    ARK_CHECK(lua->execute_script(
        "mod.dev_a", 10, "assert(ark.ipc.set_developer_mode(true) == true)", &err));
    ARK_CHECK(ipc->is_developer_mode());

    {
        const auto eval_ok = rpc_call(sock1, rx1, 20, "ark.eval", R"({"code":"DEV_A_VAL + 6","mod_id":"mod.dev_a"})");
        ARK_CHECK(eval_ok.find("result") != nullptr);
        ARK_CHECK(eval_ok.find("result")->find("result")->as_str() == "1240");

        // Cross-mod sandbox escape attempts MUST fail with -32005 Forbidden
        const auto eval_victim = rpc_call(sock1, rx1, 21, "ark.eval", R"({"code":"SECRET_VAL","mod_id":"mod.victim_b"})");
        ARK_CHECK(eval_victim.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrForbidden);

        const auto eval_mgr = rpc_call(sock1, rx1, 22, "ark.eval", R"({"code":"1","mod_id":"ark.mod_manager"})");
        ARK_CHECK(eval_mgr.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrForbidden);
        const auto trace = rpc_call(sock1, rx1, 40, "events.trace_snapshot", R"({"mod_id":"mod.dev_a"})");
        ARK_CHECK(trace.find("result") && trace.find("result")->find("listeners"));
        const auto sync_blocked = rpc_call(sock1, rx1, 41, "dev.sync", R"({"mod_id":"mod.victim_b","changes":[]})");
        ARK_CHECK(sync_blocked.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrForbidden);

        const auto bp_victim = rpc_call(sock1, rx1, 23, "dap.setBreakpoints", R"({"source":{"name":"mod.victim_b"},"lines":[3]})");
        ARK_CHECK(bp_victim.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrForbidden);

        const auto bp_trav = rpc_call(sock1, rx1, 24, "dap.setBreakpoints", R"({"source":{"path":"mod.dev_a/../mod.victim_b/main.lua"},"lines":[3]})");
        ARK_CHECK(bp_trav.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrForbidden);

        // In-scope breakpoint on mod.dev_a hits & delivers dap.stopped ONLY to authenticated client1!
        const auto bp_ok = rpc_call(sock1, rx1, 25, "dap.setBreakpoints", R"({"source":{"name":"mod.dev_a"},"lines":[12]})");
        ARK_CHECK(bp_ok.find("result") != nullptr);

        lua->dispatch_frame(0.016f);
        const auto stopped = read_json_line_from(sock1, rx1);
        ARK_CHECK(stopped.is_obj() && stopped.find("method") != nullptr);
        ARK_CHECK(stopped.find("method")->as_str() == "dap.stopped");
        ARK_CHECK(stopped.find("params")->find("mod_id")->as_str() == "mod.dev_a");

        // Verify unauthenticated sock2 received ZERO dap.stopped data
        std::string rx2;
        const auto leaked = read_json_line_from(sock2, rx2, 8);
        ARK_CHECK(leaked.is_null());

        // dap.evaluate on out-of-scope victim mod must also be forbidden
        const auto dap_eval_victim = rpc_call(sock1, rx1, 26, "dap.evaluate", R"({"expression":"SECRET_VAL","mod_id":"mod.victim_b"})");
        ARK_CHECK(dap_eval_victim.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrForbidden);
    }

    // 6. Token rotation via ark.mod_manager immediately revokes existing paired sessions & updates token file
    std::string token2;
    ARK_CHECK(lua->execute_script(
        "ark.mod_manager", -1000,
        R"LUA(
            local nt = assert(ark.ipc.rotate_token())
            assert(#nt == 64)
            assert(ark.ipc.set_dev_mod_scope({"ark.repl", "mod.dev_a", "mod.victim_b"}) == true)
        )LUA",
        &err));
    token2 = ipc->pairing_token();
    ARK_CHECK(token2.size() == 64u && token2 != token1);
    {
        std::ifstream ifs(expected_tok_file);
        std::string on_disk;
        std::getline(ifs, on_disk);
        if (!on_disk.empty() && on_disk.back() == '\r') on_disk.pop_back();
        ARK_CHECK(on_disk == token2);
    }
    ARK_CHECK(ipc->authenticated_client_count() == 0u);

    // Previously authenticated client1 is now rejected (-32004) until re-pairing with token2!
    {
        const auto revoked = rpc_call(sock1, rx1, 30, "ark.ping", "{}");
        ARK_CHECK(revoked.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrUnauthorized);

        const auto re_hs = rpc_call(
            sock1, rx1, 31, "ark.handshake",
            R"({"client_name":"m9_10","protocol_version":"1.0","token":")" + token2 + R"(","mod_scope":["mod.victim_b"]})");
        ARK_CHECK(re_hs.find("result") != nullptr && re_hs.find("result")->find("authenticated")->as_bool(false));

        // Now explicitly authorized by ark.mod_manager, mod.victim_b succeeds while mod.dev_a is NOT in this session's narrowed scope!
        const auto v_ok = rpc_call(sock1, rx1, 32, "ark.eval", R"({"code":"SECRET_VAL","mod_id":"mod.victim_b"})");
        ARK_CHECK(v_ok.find("result")->find("result")->as_str() == "victim_secret_99");
        const auto a_narrowed = rpc_call(sock1, rx1, 33, "ark.eval", R"({"code":"DEV_A_VAL","mod_id":"mod.dev_a"})");
        ARK_CHECK(a_narrowed.find("error")->find("code")->as_int() == IpcJsonRpcRouter::kErrForbidden);
    }

    // 7. Client disconnect revokes its session cleanly
    close_client(sock1);
    close_client(sock2);
    for (int i = 0; i < 40 && ipc->authenticated_client_count() > 0; ++i) {
        ipc->drain_on_main_thread();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    ARK_CHECK(ipc->authenticated_client_count() == 0u);

    // 8. Stopping the server removes ipc_pairing_token.txt from disk and wipes the in-memory token
    ARK_CHECK(lua->execute_script("mod.dev_a", 10, "assert(ark.ipc.stop_server() == true)", &err));
    ARK_CHECK(!ipc->is_running());
    ARK_CHECK(ipc->pairing_token().empty());
    ARK_CHECK(!fs::exists(expected_tok_file));

    host.shutdown();
    fs::remove_all(tmp, ec);
}


ARK_REGISTER_TEST(ui_ipc, test_local_ipc_loopback_tcp_websocket_and_editor_sync_e2e);
ARK_REGISTER_TEST(ui_ipc, test_ipc_jsonrpc_v1_repl_and_lua_dap);
ARK_REGISTER_TEST(ui_ipc, test_ipc_session_pairing_auth_and_dev_scope);

} // namespace ark::tests
