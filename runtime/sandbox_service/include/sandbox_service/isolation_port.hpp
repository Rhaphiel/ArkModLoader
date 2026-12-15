#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ark_api.h"

namespace ark::runtime {

/**
 * Two-Tier Score Isolation Policy for Custom Songs:
 *  - NotSaved  : All runs on protected custom songs latch NOT SAVED (no local SQLite save)
 *                and block online submission & cloud sync.
 *  - LocalOnly : Clean (unmodified) runs on custom songs retain local SQLite best scores & clear
 *                lamps on Song Select while strictly blocking online submission and stripping
 *                custom IDs from cloud sync exports.
 */
enum class CustomSongScorePolicy : uint8_t {
    NotSaved  = 0,
    LocalOnly = 1
};

struct CommunityIsolationPolicy {
    bool active = false;
    std::string server_id;
    std::string api_origin; /* Verified non-official origin (NEVER *.lowiro.com) */
    bool allow_custom_song_scores = false;
    bool allow_modified_gameplay_scores = false;
    bool allow_cloud_sync_custom_songs = false;
};

struct IsolationRuntimeStatus {
    bool online_eligible_hooked = false;
    bool normal_submit_hooked = false;
    size_t result_submits_hooked = 0;
    bool http_send_guard_hooked = false;
    bool cloud_scores_hooked = false;
    bool cloud_clears_hooked = false;
    size_t result_builders_hooked = 0;
    bool sqlite_ready = false;
    size_t pending_purge_count = 0;
    CustomSongScorePolicy custom_song_policy = CustomSongScorePolicy::NotSaved;
    ArkSandboxMode sandbox_mode = ARK_SANDBOX_STANDARD;
    ArkNetworkMode network_mode = ARK_NET_MODE_OFFICIAL;
    bool community_mode_active = false;
};

struct NativeLocalScoreRecord {
    std::string song_id;
    int32_t difficulty = 2;
    int32_t score = 0;
    int32_t max_pure = 0;
    int32_t pure = 0;
    int32_t far = 0;
    int32_t lost = 0;
    int32_t clear_type = -1; // Native Arcaea clearType: 0=TL, 1=NC, 2=FR, 3=PM, 4=EC, 5=HC
    int64_t date = 0;
};

/**
 * Narrow Pure-Virtual Service Port for Sandbox & Official-Server Isolation (`isolation`).
 */
class ISandboxIsolationPort {
public:
    static constexpr std::string_view kPortName = "ISandboxIsolationPort";

    virtual ~ISandboxIsolationPort() = default;

    [[nodiscard]] virtual bool inline_hooks_installed() const noexcept = 0;
    [[nodiscard]] virtual IsolationRuntimeStatus runtime_status() const = 0;
    [[nodiscard]] virtual ArkSandboxMode sandbox_mode() const noexcept = 0;
    [[nodiscard]] virtual ArkNetworkMode network_mode() const noexcept = 0;
    virtual void set_network_mode(ArkNetworkMode mode, const CommunityIsolationPolicy& policy = {}) = 0;

    virtual void set_custom_song_score_policy(CustomSongScorePolicy policy) = 0;
    [[nodiscard]] virtual CustomSongScorePolicy custom_song_score_policy() const = 0;

    virtual void set_official_song_ids(std::set<std::string> official_ids) = 0;
    [[nodiscard]] virtual bool is_official_song(std::string_view song_id) const = 0;

    virtual bool register_protected_song(std::string_view song_id, bool keep_local_scores = false) = 0;
    virtual std::vector<bool> register_protected_songs_batch(
        const std::vector<std::pair<std::string, bool>>& entries) = 0;
    virtual bool unregister_protected_song(std::string_view song_id) = 0;
    [[nodiscard]] virtual bool is_protected_song(std::string_view song_id) const = 0;

    virtual void begin_gameplay_session_for_scene(void* scene_ptr) = 0;
    virtual void begin_gameplay_session(std::string_view song_id, void* scene_ptr = nullptr) = 0;
    virtual void end_gameplay_session() = 0;
    [[nodiscard]] virtual std::string active_song_id() const = 0;

    virtual void mark_session_modified(std::string_view reason) = 0;
    virtual void latch_chart_not_saved(std::string_view reason) = 0;
    virtual void set_force_not_saved(bool force) = 0;
    [[nodiscard]] virtual bool is_session_modified() const = 0;
    void set_playfield_controlled(bool active) noexcept {
        playfield_controlled_.store(active, std::memory_order_release);
    }
    [[nodiscard]] bool is_playfield_controlled() const noexcept {
        return playfield_controlled_.load(std::memory_order_acquire);
    }
    void set_playfield_participants(std::vector<std::string> participants) {
        std::lock_guard lock(playfield_mutex_);
        playfield_participants_ = std::move(participants);
    }
    [[nodiscard]] bool allows_playfield_mutation(std::string_view mod_id) const {
        if (!is_playfield_controlled()) return true;
        std::lock_guard lock(playfield_mutex_);
        for (const auto& id : playfield_participants_) if (id == mod_id) return true;
        return false;
    }
    [[nodiscard]] virtual std::vector<std::string> modification_reasons() const = 0;

    [[nodiscard]] virtual bool should_force_result_not_saved(std::string_view song_id = {}) const = 0;
    [[nodiscard]] virtual bool should_block_online_submit(std::string_view song_id = {},
                                                          uintptr_t return_rva = 0) const = 0;
    [[nodiscard]] virtual bool should_block_http_score_upload(std::string_view target_url,
                                                              std::string_view song_id = {}) const = 0;
    [[nodiscard]] virtual bool should_exclude_from_cloud_sync(std::string_view song_id) const = 0;

    /* Controlled engine reflection offline isolation guard (WP-2.2.0-A):
     * Atomically verifies ARK_SANDBOX_OFFLINE (and native isolation hooks when requested),
     * latches NOT SAVED, and hard-blocks official *.lowiro.com online sync. */
    [[nodiscard]] virtual bool is_reflect_isolation_latched() const = 0;
    [[nodiscard]] virtual bool should_block_official_http_request(std::string_view target_url) const = 0;
    virtual bool enforce_offline_reflect_guard(std::string_view mod_id,
                                               std::string_view action,
                                               bool require_native_hooks,
                                               std::string* out_error = nullptr) = 0;

    virtual bool purge_custom_song_scores(const std::vector<std::string>& song_ids,
                                          std::string* out_error = nullptr) = 0;
    virtual size_t flush_pending_score_purges(std::string* out_error = nullptr) = 0;

    /* Read-only snapshot of native local best scores & clear types from ScoreManager SQLite DB */
    [[nodiscard]] virtual std::vector<NativeLocalScoreRecord> read_native_local_scores() const {
        return {};
    }

private:
    std::atomic<bool> playfield_controlled_{false};
    mutable std::mutex playfield_mutex_;
    std::vector<std::string> playfield_participants_;
};

[[nodiscard]] bool is_valid_custom_song_id(std::string_view song_id) noexcept;

} // namespace ark::runtime
