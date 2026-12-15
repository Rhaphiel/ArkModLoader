#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "game/views/memory_view.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

struct OnlineIsolationSignatureStatus {
    bool online_eligible_ok = false;
    bool cloud_scores_ok = false;
    bool cloud_clears_ok = false;
    bool reload_score_rows_ok = false;
    bool rebuild_score_objects_ok = false;
    bool normal_submit_ok = false;
    bool normal_offline_ok = false;
    bool http_send_ok = false;
    size_t result_submits_matched = 0;
    size_t result_offlines_matched = 0;
    size_t result_builders_matched = 0;
    bool result_builders_ok = false;

    [[nodiscard]] bool all_ok() const noexcept {
        return online_eligible_ok && cloud_scores_ok && cloud_clears_ok &&
               reload_score_rows_ok && rebuild_score_objects_ok &&
               normal_submit_ok && normal_offline_ok && http_send_ok &&
               result_submits_matched == 7 && result_offlines_matched == 7 &&
               result_builders_ok;
    }
};

/**
 * OnlineSyncIsolator - Strict Two-Tier Offline Sandbox & Leaderboard Isolation Guard.
 *
 * Tier A (NOT SAVED Latch):
 *  - Hooks all 5 native result-panel builders (`0x1489FA8`, `0x1063CF0`, `0xF57350`, `0xB87EBC`,
 *    `0x777364`) to write `ResultData + 172 = 1`, which BOTH displays `notsaved_back`/`notsaved_text`
 *    AND prevents local SQLite score persistence at `0x1337E1C` + online upload at `0x1337EB0`.
 *  - Latched from chart construction time so disabling Practice/SpecialChallenge mid-run cannot
 *    un-taint an already modified session.
 *
 * Tier B (Custom Song Local-Only Retention & Cloud Protection):
 *  - Hooks `ScorePolicy::online_eligible` (`0x184D530`) and `ScorePolicy::normal_submit`
 *    (`0x0BF10F8` -> `normal_offline` `0x11A5D80`) so protected custom songs never upload to servers.
 *  - Hooks `ScorePolicy::cloud_scores` (`0x106F5CC`) and `ScorePolicy::cloud_clears` (`0x0FDB150`)
 *    with a 336-byte shadow-vector filter stripping custom song IDs before cloud serialization.
 *  - Provides transactional (`SAVEPOINT`) custom-song SQLite score/clear purge + in-memory cache
 *    rebuild (`reload_score_rows` + `rebuild_score_objects`) + durable retry queue (strictly
 *    refusing official song IDs).
 *
 * Does NOT touch DRM, purchases, or official paid-pack unlocks.
 */
class OnlineSyncIsolator : public ISandboxIsolationPort {
public:
    explicit OnlineSyncIsolator(core::ILogger* logger = nullptr);
    ~OnlineSyncIsolator() override;

    /* Validate custom song IDs (alphanumeric, '_', '-', 1..96 chars) */
    static bool is_valid_song_id(std::string_view song_id) noexcept;

    /* Check if a return RVA belongs to the verified post-panel result upload checks (all 8 ResultScenes) */
    static bool is_result_upload_check_rva(uintptr_t return_rva,
                                           const bindings::ResolvedBindings& bindings) noexcept;
    static bool is_result_upload_check_rva(uintptr_t return_rva) noexcept;

    /* Check if a native HttpClient request is a score submission POST (/score/song) */
    static bool is_score_upload_http_request(int32_t req_type, std::string_view url) noexcept;

    /* Returns true if URL targets an official *.lowiro.com host (always strictly isolated). */
    static bool is_official_server_url(std::string_view url) noexcept;

    /* Verify all online-isolation & NOT SAVED native entry signatures on the host binary */
    [[nodiscard]] OnlineIsolationSignatureStatus verify_host_signatures(const core::IBinaryImage& image) const;

    /**
     * Installs all 9 chained inline hooks via `NativeHookRegistry` (5 NOT SAVED result
     * builders + online_eligible + normal_submit + cloud_scores + cloud_clears) and resolves
     * host SQLite symbols for safe custom-song score cleanup.
     */
    bool install_chained_hooks(const core::IBinaryImage& image, core::NativeHookRegistry& registry);

    void uninstall_inline_hooks();
    [[nodiscard]] bool inline_hooks_installed() const noexcept override { return inline_installed_; }
    [[nodiscard]] IsolationRuntimeStatus runtime_status() const override;

    /* Sandbox mode (ARK_SANDBOX_OFFLINE unconditionally blocks ALL score uploads to official servers) */
    void set_sandbox_mode(ArkSandboxMode mode);
    [[nodiscard]] ArkSandboxMode sandbox_mode() const noexcept override;

    /* Network mode & optional verified non-official Community Server policy.
     * Official *.lowiro.com traffic ALWAYS ignores community relaxations. */
    void set_network_mode(ArkNetworkMode mode, const CommunityIsolationPolicy& policy = {}) override;
    [[nodiscard]] ArkNetworkMode network_mode() const noexcept override;
    [[nodiscard]] CommunityIsolationPolicy community_policy() const;

    /* Two-tier custom song score policy */
    void set_custom_song_score_policy(CustomSongScorePolicy policy) override;
    [[nodiscard]] CustomSongScorePolicy custom_song_score_policy() const override;

    /* Official song ID guard set (loaded from pristine songs/songlist; strictly protected from purge) */
    void set_official_song_ids(std::set<std::string> official_ids) override;
    [[nodiscard]] bool is_official_song(std::string_view song_id) const override;

    /* Custom / sandbox song registry (automatically excluded from cloud sync & online submit) */
    bool register_protected_song(std::string_view song_id, bool keep_local_scores = false) override;
    std::vector<bool> register_protected_songs_batch(const std::vector<std::pair<std::string, bool>>& entries) override;
    void set_local_score_ids_path(std::string file_path);
    void register_protected_songs(const std::vector<std::string>& song_ids);
    bool unregister_protected_song(std::string_view song_id) override;
    [[nodiscard]] bool is_protected_song(std::string_view song_id) const override;
    [[nodiscard]] size_t protected_song_count() const;

    /* Gameplay session tracking */
    void begin_gameplay_session_for_scene(void* scene_ptr) override;
    void begin_gameplay_session(std::string_view song_id, void* scene_ptr = nullptr) override;
    void end_gameplay_session() override;
    [[nodiscard]] std::string active_song_id() const override;

    /* Internal logging helper for blocked uploads & NOT SAVED latches */
    void log_isolation_event(std::string_view stage, std::string_view detail) const;

    /* Session modification flags (sticky latch until next clean begin_gameplay_session) */
    void mark_session_modified(std::string_view reason) override;
    void latch_chart_not_saved(std::string_view reason) override;
    void set_force_not_saved(bool force) override;
    [[nodiscard]] bool is_session_modified() const override;
    [[nodiscard]] bool is_force_not_saved() const;
    [[nodiscard]] std::vector<std::string> modification_reasons() const override;

    /**
     * Tier A predicate: returns true if `ResultData + 172` MUST be set to 1 (displaying NOT SAVED
     * and blocking native local SQLite persistence).
     */
    [[nodiscard]] bool should_force_result_not_saved(std::string_view song_id = {}) const override;

    /**
     * Tier A + B online-submission guard predicate.
     * - If `return_rva != 0` and NOT one of the 6 verified result-upload return RVAs,
     *   returns false so unrelated network calls (settings, login) are unaffected.
     * - Returns true if `song_id` (or active_song_id) is a protected custom song, OR
     *   the current gameplay session was modified by any gameplay/practice/challenge mod,
     *   OR `force_not_saved` was explicitly set.
     */
    [[nodiscard]] bool should_block_online_submit(std::string_view song_id = {},
                                                  uintptr_t return_rva = 0) const override;

    /**
     * Defense-in-depth HTTP score upload guard predicate (called by HttpClient::send hook).
     * Even when Community Mode is active, any score POST targeting *.lowiro.com STILL obeys
     * the strict official isolation rules.
     */
    [[nodiscard]] bool should_block_http_score_upload(std::string_view target_url,
                                                      std::string_view song_id = {}) const override;

    /**
     * Cloud-sync filter predicate: returns true if the song record must be stripped
     * from cloud score/clear synchronization payloads.
     */
    [[nodiscard]] bool should_exclude_from_cloud_sync(std::string_view song_id) const override;

    /* Controlled engine reflection offline guard: requires ARK_SANDBOX_OFFLINE, latches NOT SAVED
     * permanently for the runtime session, and hard-blocks official *.lowiro.com traffic. */
    [[nodiscard]] bool is_reflect_isolation_latched() const override;
    [[nodiscard]] bool should_block_official_http_request(std::string_view target_url) const override;
    bool enforce_offline_reflect_guard(std::string_view mod_id,
                                       std::string_view action,
                                       bool require_native_hooks,
                                       std::string* out_error = nullptr) override;

    /* Safe Custom-Song SQLite Purge & Durable Retry Queue (NEVER touches official song IDs) */
    void set_purge_queue_path(std::string file_path);
    bool queue_custom_song_score_purge(const std::vector<std::string>& song_ids,
                                       std::string* out_error = nullptr);
    bool purge_custom_song_scores(const std::vector<std::string>& song_ids,
                                  std::string* out_error = nullptr) override;
    size_t flush_pending_score_purges(std::string* out_error = nullptr) override;
    [[nodiscard]] std::vector<std::string> pending_score_purges() const;
    [[nodiscard]] std::vector<NativeLocalScoreRecord> read_native_local_scores() const override;

private:
    struct SqliteApi {
        using ExecFn        = int (*)(void*, const char*, void*, void*, char**);
        using PrepareFn     = int (*)(void*, const char*, int, void**, const char**);
        using BindTextFn    = int (*)(void*, int, const char*, int, void (*)(void*));
        using StepFn        = int (*)(void*);
        using FinalizeFn    = int (*)(void*);
        using ColumnTextFn  = const unsigned char* (*)(void*, int);
        using ColumnIntFn   = int (*)(void*, int);
        using ColumnInt64Fn = int64_t (*)(void*, int);

        ExecFn exec = nullptr;
        PrepareFn prepare = nullptr;
        BindTextFn bind_text = nullptr;
        StepFn step = nullptr;
        FinalizeFn finalize = nullptr;
        ColumnTextFn column_text = nullptr;
        ColumnIntFn column_int = nullptr;
        ColumnInt64Fn column_int64 = nullptr;

        [[nodiscard]] bool ready() const noexcept {
            return exec && prepare && bind_text && step && finalize;
        }
        [[nodiscard]] bool read_ready() const noexcept {
            return prepare && step && finalize && column_text && column_int;
        }
    };

    void bind_host_sqlite_and_helpers(const core::IBinaryImage& image);
    bool validate_purgeable_custom_id_locked(std::string_view song_id, std::string* out_error) const;
    void load_purge_queue_locked();
    void save_purge_queue_locked() const;
    bool execute_sqlite_purge_locked(const std::vector<std::string>& song_ids,
                                     bool* out_db_unavailable,
                                     std::string* out_error);

    core::ILogger* logger_ = nullptr;
    core::NativeHookRegistry* registry_ = nullptr;
    std::vector<uint64_t> chained_handles_;
    uintptr_t host_base_ = 0;
    std::array<uintptr_t, 7> result_offline_addrs_{};
    uintptr_t reload_score_rows_addr_ = 0;
    uintptr_t rebuild_score_objects_addr_ = 0;
    SqliteApi sqlite_{};

    bool inline_installed_ = false;
    bool online_eligible_hooked_ = false;
    bool normal_submit_hooked_ = false;
    size_t result_submits_hooked_ = 0;
    bool http_send_guard_hooked_ = false;
    bool cloud_scores_hooked_ = false;
    bool cloud_clears_hooked_ = false;
    size_t result_builders_hooked_ = 0;

    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};
    bindings::BindingsHolder bindings_{};
    std::atomic<ArkNetworkMode> network_mode_{ARK_NET_MODE_OFFICIAL};

    mutable std::mutex mutex_;
    CommunityIsolationPolicy community_policy_{};
    void* session_scene_ = nullptr;
    CustomSongScorePolicy custom_song_policy_ = CustomSongScorePolicy::NotSaved;
    std::set<std::string> official_songs_;
    bool official_songs_known_ = false;
    std::set<std::string> protected_songs_;
    std::set<std::string> local_score_songs_;
    std::string local_score_ids_path_;
    std::string active_song_id_;
    std::set<std::string> session_reasons_;
    bool force_not_saved_ = false;
    bool reflect_isolation_latched_ = false;
    std::string purge_queue_path_;
    std::set<std::string> pending_purges_;
};

} // namespace ark::runtime
