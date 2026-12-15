#include "hook_service/hook_arbitration_service.hpp"

#include <algorithm>
#include <utility>

namespace ark::runtime {

namespace {

std::string mode_mask_string(uint32_t mask) {
    std::string out;
    auto add = [&](const char* name) {
        if (!out.empty()) out += ",";
        out += name;
    };
    if (mask & kHookModeObserve) add("observe");
    if (mask & kHookModeModify) add("modify");
    if (mask & kHookModeReplace) add("replace");
    return out;
}

} // namespace

HookArbitrationService::HookArbitrationService(IRegistryPort* registry, core::ILogger* logger)
    : registry_(registry), logger_(logger) {
    seed_builtin_points();
}

void HookArbitrationService::set_high_risk_hook_callback(HighRiskHookCallback cb) {
    std::lock_guard lock(mutex_);
    high_risk_cb_ = std::move(cb);
}

bool HookArbitrationService::is_high_risk_edit_point(std::string_view point_id) noexcept {
    return point_id == "ark:net.http_request" ||
           point_id == "ark:modes.modifier_apply" ||
           point_id.find("judge") != std::string_view::npos ||
           point_id.find("score") != std::string_view::npos ||
           point_id.find("upload") != std::string_view::npos;
}

void HookArbitrationService::seed_builtin_points() {
    const HookPointDescriptor builtins[] = {
        {"ark:pack_select.presentation",
         "Exclusive UI presentation takeover for PackListLayer inside SongSelectScene",
         "ark:native_pack_select",
         kHookModeObserve | kHookModeReplace,
         AccessTier::Standard,
         ""},
        {"ark:song_select.presentation",
         "Exclusive UI presentation takeover for SongSelectScene (auto-restores native UI on release/unload)",
         "ark:native_song_select",
         kHookModeObserve | kHookModeReplace,
         AccessTier::Standard,
         ""},
        {"ark:song_select.selection",
         "Selection state observation and view filtering for SongSelectScene",
         "ark:native_song_select",
         kHookModeObserve | kHookModeModify,
         AccessTier::Standard,
         ""},
        {"ark:play.before_launch",
         "Pre-launch gate observation and deterministic launch-decision modifiers",
         "ark:native_play_launcher",
         kHookModeObserve | kHookModeModify,
         AccessTier::Standard,
         ""},
        {"ark:play.intro_cutscene",
         "HiddenSongIntroLayer / FinaleSongIntroLayer pre-play cutscene observation, modification, or skip",
         "ark:native_intro_cutscene",
         kHookModeObserve | kHookModeModify | kHookModeReplace,
         AccessTier::Standard,
         ""},
        {"ark:play.result",
         "Completed gameplay run result observation",
         "ark:native_results",
         kHookModeObserve,
         AccessTier::Standard,
         ""},
        {"ark:results.before_show",
         "Independent post-run results presentation observation, route modification, or exclusive replacement",
         "ark:native_results",
         kHookModeObserve | kHookModeModify | kHookModeReplace,
         AccessTier::Standard,
         ""},
        {"ark:game.hud",
         "GameScene HUD presentation observation, modification, or exclusive replacement",
         "ark:native_hud",
         kHookModeObserve | kHookModeModify | kHookModeReplace,
         AccessTier::Standard,
         ""},
        {"ark:story.browser_presentation",
         "Exclusive UI presentation takeover for StorySceneV2 custom story browser",
         "ark:native_story_browser",
         kHookModeObserve | kHookModeReplace,
         AccessTier::Standard,
         ""},
        {"ark:story.script",
         "Custom story/VNScript command and presentation extension point",
         "ark:native_vn_script",
         kHookModeObserve | kHookModeModify | kHookModeReplace,
         AccessTier::Standard,
         ""},
        {"ark:world.attempt_result",
         "Result of settling a custom World Mode attempt in local storage",
         "ark:world",
         kHookModeObserve,
         AccessTier::Standard,
         ""},
        {"ark:world.step_formula",
         "Offline/custom world map step calculation modifier or replacement",
         "ark:native_world_step",
         kHookModeObserve | kHookModeModify | kHookModeReplace,
         AccessTier::OfflineNotSaved,
         ""},
        {"ark:world.map_presentation",
         "Custom World Map tile rendering and step movement presentation takeover",
         "ark:native_world_map",
         kHookModeObserve | kHookModeReplace,
         AccessTier::Standard,
         ""},
        {"ark:net.http_request",
         "Controlled network observation, offline mock, or explicit custom-endpoint routing",
         "ark:native_http_client",
         kHookModeObserve | kHookModeModify | kHookModeReplace,
         AccessTier::CapabilityGated,
         "net_route"},
        {"ark:modes.course_presentation",
         "Custom CourseSelectScene presentation takeover with automatic native UI restore",
         "ark:native_course_select",
         kHookModeObserve | kHookModeReplace,
         AccessTier::Standard,
         ""},
        {"ark:modes.modifier_apply",
         "Composable gameplay/visual modifier observation and application hook",
         "ark:modes",
         kHookModeObserve | kHookModeModify,
         AccessTier::OfflineNotSaved,
         ""},
        {"ark:replay.ghost_hud",
         "Real-time Ghost / PB pace delta HUD observation or custom HUD replacement",
         "ark:replay",
         kHookModeObserve | kHookModeReplace,
         AccessTier::Standard,
         ""},
    };
    for (const auto& pt : builtins) {
        register_point(pt);
    }
}

void HookArbitrationService::mirror_point_to_registry(const HookPointDescriptor& desc) {
    if (!registry_) return;
    TypeDescriptor td;
    td.kind = "hook_point";
    td.id = desc.id;
    const size_t colon = desc.id.find(':');
    td.owner_mod_id = (colon != std::string::npos) ? desc.id.substr(0, colon) : "ark";
    td.version = ARK_LOADER_VERSION;
    td.description = desc.description;
    td.access_tier = desc.access_tier;
    td.required_capability = desc.required_capability;
    td.builtin = (td.owner_mod_id == kBuiltinRegistryNamespace);
    td.attributes["default_provider"] = desc.default_provider;
    td.attributes["modes"] = mode_mask_string(desc.allowed_modes);
    (void)registry_->register_or_update_internal(std::move(td));
}

bool HookArbitrationService::register_point(HookPointDescriptor desc,
                                            HookDefaultFallbackFn default_fallback) {
    if (desc.id.empty() || desc.allowed_modes == 0) return false;
    HookPointDescriptor mirror = desc;
    {
        std::lock_guard lock(mutex_);
        auto& rec = points_[desc.id];
        rec.descriptor = std::move(desc);
        if (default_fallback) {
            rec.default_fallback = std::move(default_fallback);
        }
    }
    mirror_point_to_registry(mirror);
    return true;
}

bool HookArbitrationService::set_default_fallback(std::string_view point_id,
                                                  HookDefaultFallbackFn default_fallback) {
    std::lock_guard lock(mutex_);
    auto it = points_.find(std::string(point_id));
    if (it == points_.end()) return false;
    it->second.default_fallback = std::move(default_fallback);
    return true;
}

HookHandle HookArbitrationService::add_observer(std::string_view point_id,
                                                std::string owner_mod_id,
                                                int32_t priority,
                                                HookObserverFn fn,
                                                std::string* out_error) {
    if (!fn) {
        if (out_error) *out_error = "observer callback must not be null";
        return kInvalidHookHandle;
    }
    std::lock_guard lock(mutex_);
    auto it = points_.find(std::string(point_id));
    if (it == points_.end()) {
        if (out_error) *out_error = "unknown hook point: " + std::string(point_id);
        return kInvalidHookHandle;
    }
    if ((it->second.descriptor.allowed_modes & kHookModeObserve) == 0) {
        if (out_error) *out_error = "hook point does not support observers: " + std::string(point_id);
        return kInvalidHookHandle;
    }
    const HookHandle h = next_handle_++;
    auto& vec = it->second.observers;
    vec.push_back(ObserverEntry{h, std::move(owner_mod_id), priority, std::move(fn)});
    std::stable_sort(vec.begin(), vec.end(), [](const ObserverEntry& a, const ObserverEntry& b) {
        if (a.priority != b.priority) return a.priority > b.priority;
        return a.handle < b.handle;
    });
    return h;
}

HookHandle HookArbitrationService::add_modifier(std::string_view point_id,
                                                std::string owner_mod_id,
                                                int32_t priority,
                                                HookModifierFn fn,
                                                std::string* out_error) {
    if (!fn) {
        if (out_error) *out_error = "modifier callback must not be null";
        return kInvalidHookHandle;
    }
    HookHandle h = kInvalidHookHandle;
    HighRiskHookCallback hr_cb;
    const std::string mod_copy = owner_mod_id;
    {
        std::lock_guard lock(mutex_);
        auto it = points_.find(std::string(point_id));
        if (it == points_.end()) {
            if (out_error) *out_error = "unknown hook point: " + std::string(point_id);
            return kInvalidHookHandle;
        }
        if ((it->second.descriptor.allowed_modes & kHookModeModify) == 0) {
            if (out_error) *out_error = "hook point does not support modifiers: " + std::string(point_id);
            return kInvalidHookHandle;
        }
        h = next_handle_++;
        auto& vec = it->second.modifiers;
        vec.push_back(ModifierEntry{h, std::move(owner_mod_id), priority, std::move(fn)});
        std::stable_sort(vec.begin(), vec.end(), [](const ModifierEntry& a, const ModifierEntry& b) {
            if (a.priority != b.priority) return a.priority > b.priority;
            return a.handle < b.handle;
        });
        if (!mod_copy.empty() && !mod_copy.starts_with("ark:") && is_high_risk_edit_point(point_id)) {
            hr_cb = high_risk_cb_;
        }
    }
    if (hr_cb) {
        hr_cb(mod_copy, "修改高风险扩展点: " + std::string(point_id));
    }
    return h;
}

ClaimResult HookArbitrationService::claim_replace(std::string_view point_id,
                                                  std::string owner_mod_id,
                                                  ClaimOptions opts,
                                                  HookReplaceFn fn,
                                                  HookReleaseFn on_release) {
    ClaimResult res{};
    if (owner_mod_id.empty()) {
        res.reason = "claim_replace requires an owning mod_id";
        return res;
    }
    if (!fn) {
        res.reason = "claim_replace callback must not be null";
        return res;
    }

    HookReleaseFn superseded_release;
    std::string superseded_reason;
    HighRiskHookCallback hr_cb;

    {
        std::lock_guard lock(mutex_);
        auto it = points_.find(std::string(point_id));
        if (it == points_.end()) {
            res.reason = "unknown hook point: " + std::string(point_id);
            return res;
        }
        auto& rec = it->second;
        if ((rec.descriptor.allowed_modes & kHookModeReplace) == 0) {
            res.reason = "hook point does not allow replacement claims: " + std::string(point_id);
            return res;
        }

        if (rec.active_claim) {
            const auto& cur = *rec.active_claim;
            const bool same_owner = (cur.owner_mod_id == owner_mod_id);
            const bool can_preempt =
                same_owner ||
                (opts.conflict_policy == HookConflictPolicy::Priority && opts.priority > cur.priority);
            if (!can_preempt) {
                res.ok = false;
                res.active_owner = cur.owner_mod_id;
                res.reason = "hook point '" + std::string(point_id) + "' is already claimed by '" +
                             cur.owner_mod_id + "' (priority=" + std::to_string(cur.priority) + ")";
                return res;
            }
            res.superseded_owner = cur.owner_mod_id;
            superseded_release = std::move(rec.active_claim->on_release);
            superseded_reason = same_owner ? "replaced_by_owner" : "superseded";
        }

        const HookHandle h = next_handle_++;
        ++rec.claim_epoch;
        rec.active_claim = ClaimEntry{
            h, owner_mod_id, opts.priority, std::move(opts.reason), std::move(fn), std::move(on_release)};
        res.ok = true;
        res.handle = h;
        res.active_owner = owner_mod_id;
        if (!owner_mod_id.empty() && !owner_mod_id.starts_with("ark:") && is_high_risk_edit_point(point_id)) {
            hr_cb = high_risk_cb_;
        }
    }

    if (superseded_release) {
        superseded_release(superseded_reason);
    }
    if (hr_cb) {
        hr_cb(res.active_owner, "接管高风险扩展点: " + std::string(point_id));
    }
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "Hooks",
                     "Claim granted on '" + std::string(point_id) + "' to '" + res.active_owner +
                         "'" + (res.superseded_owner.empty() ? "" : " (superseded '" + res.superseded_owner + "')"));
    }
    return res;
}

bool HookArbitrationService::release(HookHandle handle, std::string_view requester_mod_id) {
    if (handle == kInvalidHookHandle) return false;
    HookReleaseFn on_release;
    HookDefaultFallbackFn fallback;
    std::string released_point_id;
    uint64_t expected_epoch = 0;
    bool released = false;

    {
        std::lock_guard lock(mutex_);
        for (auto& [pid, rec] : points_) {
            for (auto it = rec.observers.begin(); it != rec.observers.end(); ++it) {
                if (it->handle == handle) {
                    if (!requester_mod_id.empty() && it->owner_mod_id != requester_mod_id) return false;
                    rec.observers.erase(it);
                    return true;
                }
            }
            for (auto it = rec.modifiers.begin(); it != rec.modifiers.end(); ++it) {
                if (it->handle == handle) {
                    if (!requester_mod_id.empty() && it->owner_mod_id != requester_mod_id) return false;
                    rec.modifiers.erase(it);
                    return true;
                }
            }
            if (rec.active_claim && rec.active_claim->handle == handle) {
                if (!requester_mod_id.empty() && rec.active_claim->owner_mod_id != requester_mod_id) {
                    return false;
                }
                on_release = std::move(rec.active_claim->on_release);
                rec.active_claim.reset();
                expected_epoch = ++rec.claim_epoch;
                released_point_id = pid;
                fallback = rec.default_fallback;
                released = true;
                break;
            }
        }
    }

    if (released) {
        if (on_release) on_release("released");
        if (fallback) {
            bool still_unclaimed = false;
            {
                std::lock_guard lock(mutex_);
                auto it = points_.find(released_point_id);
                still_unclaimed = (it != points_.end() &&
                                   it->second.claim_epoch == expected_epoch &&
                                   !it->second.active_claim);
            }
            if (still_unclaimed) fallback();
        }
    }
    return released;
}

size_t HookArbitrationService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    size_t removed = 0;
    std::vector<HookReleaseFn> releases;
    struct PendingFallback {
        std::string point_id;
        uint64_t expected_epoch = 0;
        HookDefaultFallbackFn fn;
    };
    std::vector<PendingFallback> fallbacks;

    {
        std::lock_guard lock(mutex_);
        for (auto& [pid, rec] : points_) {
            const auto obs_before = rec.observers.size();
            rec.observers.erase(std::remove_if(rec.observers.begin(), rec.observers.end(),
                                               [&](const ObserverEntry& e) { return e.owner_mod_id == mod_id; }),
                                rec.observers.end());
            removed += (obs_before - rec.observers.size());

            const auto mod_before = rec.modifiers.size();
            rec.modifiers.erase(std::remove_if(rec.modifiers.begin(), rec.modifiers.end(),
                                               [&](const ModifierEntry& e) { return e.owner_mod_id == mod_id; }),
                                rec.modifiers.end());
            removed += (mod_before - rec.modifiers.size());

            if (rec.active_claim && rec.active_claim->owner_mod_id == mod_id) {
                if (rec.active_claim->on_release) {
                    releases.push_back(std::move(rec.active_claim->on_release));
                }
                rec.active_claim.reset();
                const uint64_t epoch = ++rec.claim_epoch;
                if (rec.default_fallback) {
                    fallbacks.push_back(PendingFallback{pid, epoch, rec.default_fallback});
                }
                ++removed;
            }
        }
    }

    for (auto& rel : releases) {
        rel("mod_unloaded");
    }
    for (auto& fb : fallbacks) {
        bool still_unclaimed = false;
        {
            std::lock_guard lock(mutex_);
            auto it = points_.find(fb.point_id);
            still_unclaimed = (it != points_.end() &&
                               it->second.claim_epoch == fb.expected_epoch &&
                               !it->second.active_claim);
        }
        if (still_unclaimed && fb.fn) fb.fn();
    }
    if (removed > 0 && logger_) {
        logger_->log(ARK_LOG_INFO, "Hooks",
                     "Cleaned up " + std::to_string(removed) + " hook subscriptions/claims for mod '" +
                         std::string(mod_id) + "'");
    }
    return removed;
}

size_t HookArbitrationService::dispatch_observers(std::string_view point_id, const HookPayload& payload) const {
    std::vector<HookObserverFn> fns;
    {
        std::lock_guard lock(mutex_);
        auto it = points_.find(std::string(point_id));
        if (it == points_.end() || it->second.observers.empty()) return 0;
        fns.reserve(it->second.observers.size());
        for (const auto& e : it->second.observers) fns.push_back(e.fn);
    }
    for (const auto& fn : fns) {
        fn(payload);
    }
    return fns.size();
}

size_t HookArbitrationService::run_modifiers(std::string_view point_id, HookPayload& payload) const {
    std::vector<HookModifierFn> fns;
    {
        std::lock_guard lock(mutex_);
        auto it = points_.find(std::string(point_id));
        if (it == points_.end() || it->second.modifiers.empty()) return 0;
        fns.reserve(it->second.modifiers.size());
        for (const auto& e : it->second.modifiers) fns.push_back(e.fn);
    }
    for (const auto& fn : fns) {
        fn(payload);
    }
    return fns.size();
}

bool HookArbitrationService::invoke_replacement(std::string_view point_id, HookPayload& payload) const {
    HookReplaceFn fn;
    {
        std::lock_guard lock(mutex_);
        auto it = points_.find(std::string(point_id));
        if (it == points_.end() || !it->second.active_claim) return false;
        fn = it->second.active_claim->fn;
    }
    return fn ? fn(payload) : false;
}

bool HookArbitrationService::has_active_claim(std::string_view point_id) const {
    std::lock_guard lock(mutex_);
    auto it = points_.find(std::string(point_id));
    return it != points_.end() && it->second.active_claim.has_value();
}

std::optional<ActiveClaimInfo> HookArbitrationService::active_claim(std::string_view point_id) const {
    std::lock_guard lock(mutex_);
    auto it = points_.find(std::string(point_id));
    if (it == points_.end() || !it->second.active_claim) return std::nullopt;
    const auto& c = *it->second.active_claim;
    return ActiveClaimInfo{c.handle, it->second.descriptor.id, c.owner_mod_id, c.priority, c.reason};
}

std::optional<HookPointStatus> HookArbitrationService::describe_point(std::string_view point_id) const {
    std::lock_guard lock(mutex_);
    auto it = points_.find(std::string(point_id));
    if (it == points_.end()) return std::nullopt;
    const auto& rec = it->second;
    HookPointStatus st;
    st.descriptor = rec.descriptor;
    st.observer_count = rec.observers.size();
    st.modifier_count = rec.modifiers.size();
    if (rec.active_claim) {
        st.active_claim = ActiveClaimInfo{rec.active_claim->handle,
                                          rec.descriptor.id,
                                          rec.active_claim->owner_mod_id,
                                          rec.active_claim->priority,
                                          rec.active_claim->reason};
    }
    return st;
}

std::vector<HookPointStatus> HookArbitrationService::list_points() const {
    std::lock_guard lock(mutex_);
    std::vector<HookPointStatus> out;
    out.reserve(points_.size());
    for (const auto& [pid, rec] : points_) {
        (void)pid;
        HookPointStatus st;
        st.descriptor = rec.descriptor;
        st.observer_count = rec.observers.size();
        st.modifier_count = rec.modifiers.size();
        if (rec.active_claim) {
            st.active_claim = ActiveClaimInfo{rec.active_claim->handle,
                                              rec.descriptor.id,
                                              rec.active_claim->owner_mod_id,
                                              rec.active_claim->priority,
                                              rec.active_claim->reason};
        }
        out.push_back(std::move(st));
    }
    std::sort(out.begin(), out.end(), [](const HookPointStatus& a, const HookPointStatus& b) {
        return a.descriptor.id < b.descriptor.id;
    });
    return out;
}

} // namespace ark::runtime
