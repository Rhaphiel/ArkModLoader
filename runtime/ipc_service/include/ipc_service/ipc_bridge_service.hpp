#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "ipc_service/ipc_jsonrpc.hpp"

namespace ark::runtime {

class IScriptDebugPort;

struct IpcInboundMessage {
    uint64_t client_id = 0;
    std::string payload;
    bool is_websocket = false;
};

struct IpcClientEvent {
    uint64_t client_id = 0;
    bool connected = false;
    bool is_websocket = false;
};

/**
 * Local Loopback IPC Bridge Service (`IpcBridgeService`).
 *
 * Security & Threading Contract:
 *  - Binds STRICTLY to `127.0.0.1` (IPv4 loopback) — never `0.0.0.0`. Designed for
 *    USB `adb forward tcp:PORT tcp:PORT` and host-local PC chart editor synchronization.
 *  - Auto-detects BOTH newline-delimited UTF-8 JSON (raw TCP) AND RFC 6455 WebSocket
 *    connections on the same loopback port with zero third-party dependencies.
 *  - Background I/O thread NEVER touches Lua, Cocos2d-x, or live scene objects. All
 *    inbound messages and connect/disconnect events are posted to `MainThreadDispatcher`
 *    and delivered strictly on the main/GL thread.
 */
class IpcBridgeService {
public:
    using MessageCallback = std::function<void(const IpcInboundMessage&)>;
    using ClientEventCallback = std::function<void(const IpcClientEvent&)>;

    static constexpr uint16_t kDefaultPort = 24680;
    static constexpr size_t kMaxFrameBytes = 2u * 1024u * 1024u; /* 2 MiB */
    static constexpr size_t kMaxUnauthFrameBytes = 16u * 1024u;  /* 16 KiB before auth */
    static constexpr size_t kMaxInboxMessages = 512u;
    static constexpr size_t kMaxInboxBytes = 16u * 1024u * 1024u; /* 16 MiB total queued cap */
    static constexpr size_t kMaxUnauthInboxMessages = 8u;         /* per-client cap before auth */

    explicit IpcBridgeService(core::ILogger* logger = nullptr,
                              MainThreadDispatcher* main_thread = nullptr);
    ~IpcBridgeService();

    IpcBridgeService(const IpcBridgeService&) = delete;
    IpcBridgeService& operator=(const IpcBridgeService&) = delete;

    void bind_main_thread(MainThreadDispatcher* main_thread);
    void bind_script_host(IScriptDebugPort* host);

    /* JSON-RPC 2.0 Protocol v1 router, pairing authentication & Lua DAP/REPL bridge */
    [[nodiscard]] static constexpr std::string_view protocol_version() noexcept {
        return IpcJsonRpcRouter::kProtocolVersion;
    }
    [[nodiscard]] IpcJsonRpcRouter& rpc_router() noexcept { return rpc_router_; }
    [[nodiscard]] const IpcJsonRpcRouter& rpc_router() const noexcept { return rpc_router_; }
    size_t send_rpc_notification(std::string_view method,
                                 core::json::JsonVal params,
                                 uint64_t client_id = 0);

    /* Per-session random pairing token persistence & developer-mode scope controls */
    void set_token_file_path(std::string path);
    [[nodiscard]] std::string token_file_path() const;
    [[nodiscard]] std::string pairing_token() const;
    std::string rotate_pairing_token();
    void set_developer_mode(bool enabled);
    [[nodiscard]] bool is_developer_mode() const;
    void set_allowed_dev_mod_scopes(std::vector<std::string> mod_ids);
    void authorize_dev_mod_scope(std::string mod_id);
    [[nodiscard]] std::vector<std::string> allowed_dev_mod_scopes() const;
    [[nodiscard]] size_t authenticated_client_count() const;

    /* Server lifecycle (127.0.0.1 loopback ONLY; port=0 selects an ephemeral OS port) */
    bool start_server(uint16_t port = kDefaultPort,
                      std::string_view owner_mod_id = {},
                      std::string* out_error = nullptr);
    bool stop_server(std::string_view requester_mod_id = {});

    [[nodiscard]] bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] uint16_t bound_port() const noexcept { return bound_port_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string owner_mod_id() const;
    [[nodiscard]] size_t client_count() const;

    /* Thread-safe outbound framing (appends '\n' for raw TCP, wraps RFC 6455 text frame for WS) */
    bool send_to_client(uint64_t client_id, std::string_view payload);
    size_t broadcast(std::string_view payload);

    /* Main-thread subscription management (scoped by owner_mod_id for HotReload cleanup) */
    uint64_t subscribe_message(std::string mod_id, MessageCallback cb);
    uint64_t subscribe_client_event(std::string mod_id, ClientEventCallback cb);
    bool unsubscribe(uint64_t handle);
    void unregister_mod(std::string_view mod_id);

    /* Standalone test helper: drains the bound MainThreadDispatcher on the calling thread. */
    size_t drain_on_main_thread(size_t max_per_tick = 64);

private:
    struct ClientState;
    struct MessageSub {
        uint64_t handle = 0;
        std::string mod_id;
        MessageCallback cb;
    };
    struct ClientSub {
        uint64_t handle = 0;
        std::string mod_id;
        ClientEventCallback cb;
    };

    MainThreadDispatcher* active_dispatcher() noexcept;
    void io_thread_main();
    bool enqueue_inbound(IpcInboundMessage msg, bool authenticated);
    void enqueue_client_event(IpcClientEvent ev);
    void deliver_inbound(const IpcInboundMessage& msg);
    void deliver_client_event(const IpcClientEvent& ev);
    static bool is_allowed_ws_origin(std::string_view origin) noexcept;
    static std::string build_ws_accept_key(std::string_view client_key);
    static std::string encode_ws_frame(uint8_t opcode, std::string_view payload);
    static std::string generate_random_pairing_token();
    bool persist_pairing_token_file(std::string_view token) const;
    void remove_pairing_token_file() const;

    core::ILogger* logger_ = nullptr;
    std::unique_ptr<MainThreadDispatcher> owned_dispatcher_;
    std::atomic<MainThreadDispatcher*> dispatcher_{nullptr};
    std::string dispatcher_owner_;
    std::shared_ptr<std::atomic<bool>> alive_;
    std::shared_ptr<std::atomic<size_t>> pending_inbound_;
    std::shared_ptr<std::atomic<size_t>> pending_inbound_bytes_;
    std::shared_ptr<std::atomic<size_t>> pending_unauth_inbound_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<uint16_t> bound_port_{0};

    mutable std::mutex state_mutex_;
    std::string owner_mod_id_;
    std::string token_file_path_;
    intptr_t listen_fd_ = -1;
    uint64_t next_client_id_ = 1;
    std::unordered_map<uint64_t, std::deque<std::string>> outbound_queues_;
    std::unordered_map<uint64_t, bool> active_clients_; /* client_id -> is_websocket */

    mutable std::mutex sub_mutex_;
    uint64_t next_sub_handle_ = 1;
    std::vector<MessageSub> msg_subs_;
    std::vector<ClientSub> client_subs_;
    IpcJsonRpcRouter rpc_router_;

    std::thread io_thread_;
};

} // namespace ark::runtime
