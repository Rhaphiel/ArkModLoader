/**
 * Standalone Replay Extension — Settings Submenus & Judgement/Ghost HUD.
 */

#include "replay_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <memory>
#include <sstream>
#include <utility>

namespace ark_replay_ext {
namespace {

std::string difficulty_label(int32_t diff) {
    switch (diff) {
        case 0: return "PST";
        case 1: return "PRS";
        case 2: return "FTR";
        case 3: return "BYD";
        case 4: return "ETR";
        default: return "D" + std::to_string(diff);
    }
}

std::string format_score_grouped(int32_t score) {
    const bool neg = score < 0;
    const std::string raw = std::to_string(neg ? -static_cast<int64_t>(score) : static_cast<int64_t>(score));
    std::string out;
    out.reserve(raw.size() + raw.size() / 3 + 1);
    if (neg) out.push_back('-');
    const size_t n = raw.size();
    for (size_t i = 0; i < n; ++i) {
        if (i > 0 && ((n - i) % 3) == 0) out.push_back(',');
        out.push_back(raw[i]);
    }
    return out;
}

std::string format_duration_mmss(int32_t ms) {
    const int32_t sec = std::max<int32_t>(0, ms / 1000);
    const int32_t m = sec / 60;
    const int32_t s = sec % 60;
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02d:%02d", m, s);
    return std::string(buf);
}

std::string format_timestamp_short(int64_t unix_sec) {
    if (unix_sec <= 0) return "--";
    const std::time_t tt = static_cast<std::time_t>(unix_sec);
    std::tm tm_val{};
#if defined(_WIN32)
    if (localtime_s(&tm_val, &tt) != 0) return "--";
#else
    if (!localtime_r(&tt, &tm_val)) return "--";
#endif
    char buf[32]{};
    if (std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm_val) == 0) return "--";
    return std::string(buf);
}

std::string format_one_decimal(float v) {
    if (!std::isfinite(v)) return "0.0";
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.1f", static_cast<double>(v));
    return std::string(buf);
}

std::string gauge_mode_label(int32_t gauge_type) {
    // Native Arcaea gauge_type enum (0=Normal, 1=Easy, 2=Hard, 5=Conditional, 6..13=Survival variants).
    switch (gauge_type) {
        case 0: return "Normal";
        case 1: return "Easy";
        case 2: return "Hard";
        case 5: return "Conditional";
        case 6: return "Tempest";
        case 7: return "Fatalis";
        case 10: return "Insight";
        default:
            if (gauge_type < 0) return "未记录";
            return "Mode #" + std::to_string(gauge_type);
    }
}

} // namespace

void StandaloneReplayExtension::load_persisted_config() {
    if (!services_) return;
    if (services_->storage_get_bool) {
        bool val = false;
        if (services_->storage_get_bool(kMetadata.id, "auto_record", &val)) {
            auto_record_.store(val, std::memory_order_release);
        }
        if (services_->storage_get_bool(kMetadata.id, "save_not_saved", &val)) {
            save_not_saved_.store(val, std::memory_order_release);
        }
        if (services_->storage_get_bool(kMetadata.id, "judgement_hud", &val)) {
            judgement_hud_enabled_.store(val, std::memory_order_release);
        }
        if (services_->storage_get_bool(kMetadata.id, "auto_pb_ghost", &val)) {
            auto_pb_ghost_.store(val, std::memory_order_release);
        }
        if (services_->storage_get_bool(kMetadata.id, "ghost_hud", &val)) {
            ghost_hud_enabled_.store(val, std::memory_order_release);
        }
    }
    if (services_->storage_get_string) {
        char buf[1024]{};
        size_t len = 0;
        if (services_->storage_get_string(kMetadata.id, "replays_dir", buf, sizeof(buf), &len) && len > 0) {
            const std::string_view saved(buf, std::min(len, sizeof(buf) - 1));
            (void)set_replays_dir(saved);
        }
    }
}

void StandaloneReplayExtension::save_persisted_config() {
    if (!services_) return;
    if (services_->storage_set_bool) {
        (void)services_->storage_set_bool(kMetadata.id, "auto_record", auto_record_.load(std::memory_order_acquire));
        (void)services_->storage_set_bool(kMetadata.id, "save_not_saved", save_not_saved_.load(std::memory_order_acquire));
        (void)services_->storage_set_bool(kMetadata.id, "judgement_hud", judgement_hud_enabled_.load(std::memory_order_acquire));
        (void)services_->storage_set_bool(kMetadata.id, "auto_pb_ghost", auto_pb_ghost_.load(std::memory_order_acquire));
        (void)services_->storage_set_bool(kMetadata.id, "ghost_hud", ghost_hud_enabled_.load(std::memory_order_acquire));
    }
    if (services_->storage_set_string) {
        const std::string cur_dir = replays_dir();
        const std::string def_dir = default_replays_dir();
        const std::string to_save = (cur_dir == def_dir) ? std::string{} : cur_dir;
        (void)services_->storage_set_string(kMetadata.id, "replays_dir", to_save.c_str());
    }
    if (services_->storage_save) {
        (void)services_->storage_save(kMetadata.id);
    }
}

void StandaloneReplayExtension::populate_replay_list_submenu() {
    if (!services_ ||
        !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_clear_items) ||
        !services_->settings_mod_clear_items ||
        !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_submenu) ||
        !services_->settings_mod_register_submenu) {
        return;
    }

    (void)services_->settings_mod_clear_items(kMetadata.id, "replay", "replay_list");
    std::vector<std::unique_ptr<ReplayRowBinding>> new_bindings;
    const auto list = list_replays();

    if (list.empty()) {
        if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_text) &&
            services_->settings_mod_register_text) {
            const std::string dir = replays_dir();
            const std::string desc = dir.empty() ? "完成一局游玩后会自动保存 .arkrep 回放文件。"
                                                 : ("目录: " + dir);
            services_->settings_mod_register_text(
                kMetadata.id, "replay_list_empty", "replay", "暂无已保存回放",
                desc.c_str(), "0 条记录", "", false, "replay_list", nullptr, nullptr);
        }
        std::lock_guard lock(mutex_);
        replay_list_bindings_ = std::move(new_bindings);
        return;
    }

    const size_t cap = std::min<size_t>(list.size(), 120u);
    new_bindings.reserve(cap);
    for (size_t i = 0; i < cap; ++i) {
        const auto& s = list[i];
        auto b = std::make_unique<ReplayRowBinding>();
        b->self = this;
        b->replay_id = s.replay_id;
        ReplayRowBinding* raw = b.get();
        new_bindings.push_back(std::move(b));

        const std::string item_id = "rep_row_" + std::to_string(i);
        const std::string title = s.song_id + " [" + difficulty_label(s.difficulty) + "]  " +
                                  format_score_grouped(s.total_score);
        std::ostringstream desc;
        desc << "P " << s.pure << "(" << s.max_pure << ") F " << s.far << " L " << s.lost
             << " | EX " << s.ex_score << " | " << format_timestamp_short(s.recorded_at_unix);

        services_->settings_mod_register_submenu(
            kMetadata.id, item_id.c_str(), "replay", title.c_str(), desc.str().c_str(),
            "replay_detail", "操作 >", "replay_list",
            [](void* ud) {
                auto* row = static_cast<ReplayRowBinding*>(ud);
                if (!row || !row->self) return;
                row->self->populate_replay_detail_submenu(row->replay_id);
            },
            raw);
    }

    std::lock_guard lock(mutex_);
    replay_list_bindings_ = std::move(new_bindings);
}

void StandaloneReplayExtension::populate_replay_detail_submenu(std::string_view replay_id) {
    if (!services_ ||
        !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_clear_items) ||
        !services_->settings_mod_clear_items ||
        !services_->settings_mod_register_action) {
        return;
    }

    {
        std::lock_guard lock(mutex_);
        selected_replay_id_ = std::string(replay_id);
    }
    (void)services_->settings_mod_clear_items(kMetadata.id, "replay", "replay_detail");

    const auto loaded = load_replay(replay_id);
    if (!loaded) {
        if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_text) &&
            services_->settings_mod_register_text) {
            services_->settings_mod_register_text(
                kMetadata.id, "detail_missing", "replay", "回放不存在或已损坏",
                "文件可能已被删除或校验失败。", "--", "", false, "replay_detail", nullptr, nullptr);
        }
        return;
    }

    const auto& s = loaded->summary;
    if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_text) &&
        services_->settings_mod_register_text) {
        const std::string song_val = s.song_id + " [" + difficulty_label(s.difficulty) + "]";
        const std::string song_desc =
            std::string("状态: ") + (s.cleared ? "Clear" : "Track Lost") +
            " | 时长 " + format_duration_mmss(s.duration_ms) +
            " | 录制 " + format_timestamp_short(s.recorded_at_unix);
        services_->settings_mod_register_text(
            kMetadata.id, "detail_song", "replay", "曲目与状态",
            song_desc.c_str(), song_val.c_str(), "", false, "replay_detail", nullptr, nullptr);

        const std::string score_val = format_score_grouped(s.total_score);
        std::ostringstream score_desc;
        score_desc << "EX " << s.ex_score << " | MaxCombo " << s.max_combo
                   << " | HP " << format_one_decimal(s.final_hp);
        services_->settings_mod_register_text(
            kMetadata.id, "detail_score", "replay", "成绩与连击",
            score_desc.str().c_str(), score_val.c_str(), "", false, "replay_detail", nullptr, nullptr);

        std::ostringstream judge_val;
        judge_val << "P" << s.pure << " / F" << s.far << " / L" << s.lost;
        std::ostringstream judge_desc;
        judge_desc << "MaxPure " << s.max_pure
                   << " | 均偏 " << format_one_decimal(s.mean_delta_ms) << "ms"
                   << " | UR " << format_one_decimal(s.unstable_rate);
        services_->settings_mod_register_text(
            kMetadata.id, "detail_judge", "replay", "判定明细",
            judge_desc.str().c_str(), judge_val.str().c_str(), "", false, "replay_detail", nullptr, nullptr);

        std::ostringstream mods_str;
        if (s.active_modifiers.empty()) {
            mods_str << "无";
        } else {
            for (size_t i = 0; i < s.active_modifiers.size(); ++i) {
                if (i > 0) mods_str << ", ";
                mods_str << s.active_modifiers[i];
            }
        }
        std::ostringstream meta_val;
        meta_val << s.judge_count << " 判 / " << s.touch_count << " 触";
        std::ostringstream meta_desc;
        meta_desc << "修改器: " << mods_str.str() << " | ID: " << s.replay_id;
        services_->settings_mod_register_text(
            kMetadata.id, "detail_meta", "replay", "录制详情",
            meta_desc.str().c_str(), meta_val.str().c_str(), "", false, "replay_detail", nullptr, nullptr);

        std::string gauge_val = "未记录 (旧版v1)";
        std::string gauge_desc = "旧版回放未记录角色/技能/血条信息，将沿用当前角色配置。";
        if (has_recorded_gauge_context(s)) {
            const int32_t eff_g = (s.effective_gauge_type >= 0) ? s.effective_gauge_type : s.scene_gauge_type;
            gauge_val = gauge_mode_label(eff_g);
            std::ostringstream gd;
            gd << "角色: " << (s.partner_id >= 0 ? ("#" + std::to_string(s.partner_id)) : "默认");
            if (s.skill_sealed == 1) {
                gd << " | 技能: 已封印";
            } else if (s.skill_active == 1) {
                gd << " | 技能: 已开启";
            } else if (s.skill_active == 0) {
                gd << " | 技能: 无/未触发";
            }
            if (s.scene_gauge_type > 0) {
                gd << " | 场景血条: " << gauge_mode_label(s.scene_gauge_type);
            }
            gauge_desc = gd.str();
        }
        services_->settings_mod_register_text(
            kMetadata.id, "detail_gauge", "replay", "角色与血条",
            gauge_desc.c_str(), gauge_val.c_str(), "", false, "replay_detail", nullptr, nullptr);
    }

    services_->settings_mod_register_action(
        kMetadata.id, "detail_play", "replay", "播放此回放",
        "在离线沙盒下按录制时的判定与操作回放本次游玩（强制 NOT SAVED）。",
        "播放", "replay_detail",
        [](void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            std::string rid;
            {
                std::lock_guard lock(self->mutex_);
                rid = self->selected_replay_id_;
            }
            if (rid.empty()) return;
            if (self->sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
                if (self->platform_ && self->platform_->show_toast) {
                    self->platform_->show_toast("请先切换至离线沙盒再播放回放", 1);
                }
                return;
            }
            if (self->services_ &&
                ARK_API_HAS_FIELD(self->services_, ArkRuntimeServicesAPI, settings_ui_close) &&
                self->services_->settings_ui_close) {
                (void)self->services_->settings_ui_close();
            }
            std::string err;
            ReplayPlaybackOptions opts{};
            opts.launch_song = true;
            opts.free_camera = false;
            opts.start_ms = 0;
            if (self->start_playback(kMetadata.id, rid, opts, &err)) {
                if (self->platform_ && self->platform_->show_toast) {
                    self->platform_->show_toast("正在播放录制回放（NOT SAVED）", 0);
                }
            } else if (self->platform_ && self->platform_->show_toast) {
                const std::string msg = err.empty() ? "无法启动回放" : err;
                self->platform_->show_toast(msg.c_str(), 1);
            }
        },
        this);

    services_->settings_mod_register_action(
        kMetadata.id, "detail_ghost", "replay", "设为幽灵对比",
        "加载此回放作为幽灵目标，进入游玩时实时对比分数进度差。",
        "设为幽灵", "replay_detail",
        [](void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            std::string rid;
            {
                std::lock_guard lock(self->mutex_);
                rid = self->selected_replay_id_;
            }
            if (rid.empty()) return;
            std::string err;
            if (self->load_ghost(kMetadata.id, rid, "GHOST", &err)) {
                if (self->platform_ && self->platform_->show_toast) {
                    self->platform_->show_toast("已设为当前幽灵对比目标", 0);
                }
            } else if (self->platform_ && self->platform_->show_toast) {
                const std::string msg = err.empty() ? "加载幽灵失败" : err;
                self->platform_->show_toast(msg.c_str(), 1);
            }
        },
        this);

    services_->settings_mod_register_action(
        kMetadata.id, "detail_delete", "replay", "删除此回放",
        "永久删除本地 .arkrep 文件并同步更新 PB 索引。",
        "删除", "replay_detail",
        [](void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            std::string rid;
            {
                std::lock_guard lock(self->mutex_);
                rid = self->selected_replay_id_;
            }
            if (rid.empty()) return;
            bool bridge_ready = false;
            if (self->platform_ && self->platform_->get_status) {
                ArkPlatformBridgeStatus pst{};
                self->platform_->get_status(&pst);
                bridge_ready = (pst.jni_bridge_available != 0);
            }
            if (bridge_ready && self->platform_ && self->platform_->show_confirm) {
                const std::string msg = "确认永久删除回放记录？\n" + rid;
                const uint64_t req = self->platform_->show_confirm(
                    kMetadata.id, "确认删除回放", msg.c_str(), "删除", "取消",
                    [](uint64_t /*req_id*/, int32_t accepted, const char* /*text*/, void* /*cud*/) {
                        if (!accepted) return;
                        if (auto* ext = active_extension()) {
                            ext->delete_selected_replay_and_back();
                        }
                    },
                    nullptr);
                if (req != 0) return;
            }
            self->delete_selected_replay_and_back();
        },
        this);
}

void StandaloneReplayExtension::delete_selected_replay_and_back() {
    std::string rid;
    {
        std::lock_guard lock(mutex_);
        rid = selected_replay_id_;
        selected_replay_id_.clear();
    }
    if (rid.empty()) return;
    const bool deleted = delete_replay(rid);
    populate_replay_list_submenu();
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_ui_go_back) &&
        services_->settings_ui_go_back) {
        (void)services_->settings_ui_go_back();
    }
    if (platform_ && platform_->show_toast) {
        platform_->show_toast(deleted ? "已删除回放记录" : "回放文件不存在", deleted ? 0 : 1);
    }
}

void StandaloneReplayExtension::register_mod_settings() {
    if (!services_ || !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_category) ||
        !services_->settings_mod_register_category || !services_->settings_mod_register_toggle ||
        !services_->settings_mod_register_action) {
        return;
    }
    services_->settings_mod_register_category(kMetadata.id, "replay", "回放与幽灵", 10);
    static const char* kToggleOpts[2] = {"关闭", "开启"};

    if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_submenu) &&
        services_->settings_mod_register_submenu) {
        services_->settings_mod_register_submenu(
            kMetadata.id, "replay_manager", "replay", "回放列表与管理",
            "浏览全部已保存回放的曲目、分数、判定与时间，支持指定播放、设为幽灵或删除。",
            "replay_list", "打开 >", nullptr,
            [](void* ud) {
                if (auto* self = static_cast<StandaloneReplayExtension*>(ud)) {
                    self->populate_replay_list_submenu();
                }
            },
            this);
    }

    services_->settings_mod_register_action(
        kMetadata.id, "play_latest", "replay", "播放最近回放",
        "在离线沙盒下直接按录制轨迹播放最新保存的 .arkrep 回放（强制 NOT SAVED）。",
        "播放", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            const auto list = self->list_replays();
            if (list.empty()) {
                if (self->platform_ && self->platform_->show_toast) {
                    self->platform_->show_toast("当前回放目录暂无已保存回放", 0);
                }
                return;
            }
            if (self->sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
                if (self->platform_ && self->platform_->show_toast) {
                    self->platform_->show_toast("请先切换至离线沙盒再播放回放", 1);
                }
                return;
            }
            if (self->services_ &&
                ARK_API_HAS_FIELD(self->services_, ArkRuntimeServicesAPI, settings_ui_close) &&
                self->services_->settings_ui_close) {
                (void)self->services_->settings_ui_close();
            }
            std::string err;
            ReplayPlaybackOptions opts{};
            opts.launch_song = true;
            opts.free_camera = false;
            opts.start_ms = 0;
            const auto& latest = list.front();
            if (self->start_playback(kMetadata.id, latest.replay_id, opts, &err)) {
                if (self->platform_ && self->platform_->show_toast) {
                    const std::string msg = "正在回放: " + latest.song_id + " (" +
                                            format_score_grouped(latest.total_score) + ")";
                    self->platform_->show_toast(msg.c_str(), 0);
                }
            } else if (self->platform_ && self->platform_->show_toast) {
                const std::string msg = err.empty() ? "无法启动回放（需先切至离线沙盒）" : err;
                self->platform_->show_toast(msg.c_str(), 1);
            }
        },
        this);

    services_->settings_mod_register_toggle(
        kMetadata.id, "auto_record", "replay", "自动录制游玩回放",
        "每局开始游玩时自动录制触控与判定轨迹，并在结算时保存为本地 .arkrep 文件。",
        kToggleOpts, 2, is_auto_record_enabled() ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            self->set_auto_record(opt != 0);
            self->save_persisted_config();
        },
        this);

    services_->settings_mod_register_toggle(
        kMetadata.id, "save_not_saved", "replay", "保存 NOT SAVED 回放",
        "实验功能。其他 Mod 可能改变 NOT SAVED 对局的判定或结算，回放可能与原局不同。该类回放不会更新 PB。",
        kToggleOpts, 2, save_not_saved_.load() ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            self->save_not_saved_.store(opt != 0);
            self->save_persisted_config();
        }, this);

    services_->settings_mod_register_toggle(
        kMetadata.id, "judgement_hud", "replay", "显示顶部判定统计",
        "在回放沙盒中显示七类 Early、Late 和 Pure 判定的累计数量。",
        kToggleOpts, 2, judgement_hud_enabled_.load() ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            self->judgement_hud_enabled_.store(opt != 0);
            self->save_persisted_config();
            self->update_judgement_hud();
        }, this);

    services_->settings_mod_register_toggle(
        kMetadata.id, "auto_pb_ghost", "replay", "自动加载 PB 幽灵进度",
        "进入游玩时自动加载当前谱面最佳成绩（PB）回放用于实时分差对比。",
        kToggleOpts, 2, is_auto_pb_ghost_enabled() ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            self->set_auto_pb_ghost(opt != 0);
            self->save_persisted_config();
        },
        this);

    services_->settings_mod_register_toggle(
        kMetadata.id, "ghost_hud", "replay", "显示幽灵进度 HUD",
        "加载幽灵回放时在局内显示实时分差与进度提示 HUD。",
        kToggleOpts, 2, is_ghost_hud_enabled() ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            self->set_ghost_hud_enabled(opt != 0);
            self->save_persisted_config();
        },
        this);

    if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_text) &&
        services_->settings_mod_register_text) {
        const std::string cur_dir = replays_dir();
        services_->settings_mod_register_text(
            kMetadata.id, "replays_dir", "replay", "回放保存路径",
            "本地 .arkrep 回放与 PB 索引存储目录；留空可恢复默认目录。",
            cur_dir.c_str(), "留空恢复默认路径", true, nullptr,
            [](const char* value, void* ud) {
                auto* self = static_cast<StandaloneReplayExtension*>(ud);
                if (!self) return;
                std::string err;
                const bool ok = self->set_replays_dir(value ? std::string_view(value) : std::string_view{}, &err);
                if (ok) {
                    self->save_persisted_config();
                    if (self->platform_ && self->platform_->show_toast) {
                        const std::string msg = "回放路径已更新: " + self->replays_dir();
                        self->platform_->show_toast(msg.c_str(), 0);
                    }
                } else if (self->platform_ && self->platform_->show_toast) {
                    const std::string msg = "回放路径无效: " + (err.empty() ? std::string("无法访问目录") : err);
                    self->platform_->show_toast(msg.c_str(), 1);
                }
            },
            this);
    }

    services_->settings_mod_register_action(
        kMetadata.id, "view_stats", "replay", "查看回放目录与统计",
        "查看回放保存目录、已保存回放总数、最近录制记录与幽灵 HUD 状态。",
        "查看", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self || !self->platform_ || !self->platform_->show_alert) return;
            const auto list = self->list_replays();
            const std::string dir = self->replays_dir();
            std::ostringstream oss;
            oss << "回放保存路径:\n" << (dir.empty() ? "(未初始化 / 仅内存)" : dir) << "\n\n"
                << "已保存回放数: " << list.size() << "\n"
                << "自动录制: " << (self->is_auto_record_enabled() ? "开启" : "关闭") << "\n"
                << "自动 PB 幽灵: " << (self->is_auto_pb_ghost_enabled() ? "开启" : "关闭") << "\n"
                << "幽灵进度 HUD: " << (self->is_ghost_hud_enabled() ? "开启" : "关闭");
            if (!list.empty()) {
                oss << "\n\n最近回放:";
                const size_t show = std::min<size_t>(list.size(), 5u);
                for (size_t i = 0; i < show; ++i) {
                    const auto& s = list[i];
                    oss << "\n• " << s.song_id << " [" << difficulty_label(s.difficulty) << "] "
                        << format_score_grouped(s.total_score) << " (" << format_timestamp_short(s.recorded_at_unix) << ")";
                }
            }
            self->platform_->show_alert(kMetadata.id, "回放与幽灵状态", oss.str().c_str(), "确定", nullptr, nullptr);
        },
        this);
}

void StandaloneReplayExtension::destroy_judgement_hud() {
    if (judgement_hud_ && ui_tree_ && ui_tree_->is_handle_valid(judgement_hud_)) {
        ui_tree_->remove_handle_node(judgement_hud_);
    }
    judgement_hud_ = judgement_label_ = kInvalidNodeHandle;
    last_hud_counts_.reset();
}

JudgementCountsSnapshot StandaloneReplayExtension::judgement_counts() const {
    std::lock_guard lock(mutex_);
    const auto& counts = playback_active_ ? playback_prefix_[judge_cursor_].counts : live_judgements_;
    return {active_game_root_ != kInvalidNodeHandle, playback_active_,
            playback_active_ ? playback_state_.time_ms : last_known_time_ms_,
            counts[0], counts[1], counts[2], counts[3], counts[4], counts[5], counts[6]};
}

void StandaloneReplayExtension::set_judgement_hud_enabled(bool enabled) {
    judgement_hud_enabled_.store(enabled, std::memory_order_release);
    update_judgement_hud();
}

void StandaloneReplayExtension::update_judgement_hud() {
    if (!judgement_hud_enabled_.load(std::memory_order_acquire)) {
        destroy_judgement_hud();
        return;
    }
    if (!ui_tree_ || !ui_tree_->is_handle_valid || !ui_tree_->create_draw_node ||
        !ui_tree_->draw_solid_rect || !ui_tree_->create_label || !ui_tree_->set_handle_position ||
        !ui_tree_->set_handle_text || !ui_tree_->get_visible_rect || !ui_tree_->remove_handle_node) return;
    uint64_t root;
    JudgementCounts counts{};
    {
        std::lock_guard lock(mutex_);
        root = playback_active_ ? active_game_root_ : kInvalidNodeHandle;
        if (root) counts = playback_prefix_[judge_cursor_].counts;
    }
    if (!root || !ui_tree_->is_handle_valid(root)) {
        destroy_judgement_hud();
        return;
    }
    if (!judgement_hud_ || !ui_tree_->is_handle_valid(judgement_hud_)) {
        ArkUiVisibleRect vr{};
        if (!ui_tree_->get_visible_rect(&vr)) return;
        const float width = std::min(vr.width * 0.95f, 850.0f);
        const float center = vr.origin_x + vr.width * 0.5f;
        const float top = vr.origin_y + vr.height - 12.0f;
        judgement_hud_ = ui_tree_->create_draw_node(kMetadata.id, root, 100);
        if (!judgement_hud_) return;
        ui_tree_->draw_solid_rect(judgement_hud_, center - width * 0.5f, top - 36.0f,
                                  width, 36.0f, 14, 18, 30, 205);
        judgement_label_ = ui_tree_->create_label(kMetadata.id, judgement_hud_, "", 0.48f, 1);
        if (!judgement_label_) {
            destroy_judgement_hud();
            return;
        }
        ui_tree_->set_handle_position(judgement_label_, center, top - 18.0f);
        last_hud_counts_.reset();
    }
    if (last_hud_counts_ == counts) return;
    char text[224]{};
    std::snprintf(text, sizeof(text), "Late Lost %d  /  Late Far %d  /  Late Pure %d  /  Pure %d  /  Early Pure %d  /  Early Far %d  /  Early Lost %d",
                  counts[0], counts[1], counts[2], counts[3], counts[4], counts[5], counts[6]);
    ui_tree_->set_handle_text(judgement_label_, text);
    last_hud_counts_ = counts;
}

void StandaloneReplayExtension::destroy_ghost_hud() {
    uint64_t canvas = kInvalidNodeHandle;
    uint64_t lbl = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        canvas = ghost_hud_canvas_;
        lbl = ghost_hud_label_;
        ghost_hud_canvas_ = kInvalidNodeHandle;
        ghost_hud_label_ = kInvalidNodeHandle;
        last_hud_text_.clear();
    }
    if (ui_tree_ && ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, remove_handle_node) &&
        ui_tree_->is_handle_valid && ui_tree_->remove_handle_node) {
        if (lbl != kInvalidNodeHandle && ui_tree_->is_handle_valid(lbl)) {
            (void)ui_tree_->remove_handle_node(lbl);
        }
        if (canvas != kInvalidNodeHandle && ui_tree_->is_handle_valid(canvas)) {
            (void)ui_tree_->remove_handle_node(canvas);
        }
    }
}

void StandaloneReplayExtension::ensure_and_update_ghost_hud(const ArkGhostPaceSnapshot& pace) {
    if (!ui_tree_ || !ghost_hud_enabled_.load(std::memory_order_acquire) || !pace.active) return;
    if (!ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, remove_handle_node) ||
        !ui_tree_->get_visible_rect || !ui_tree_->is_handle_valid ||
        !ui_tree_->create_draw_node || !ui_tree_->draw_solid_rect || !ui_tree_->draw_rect ||
        !ui_tree_->create_label || !ui_tree_->set_handle_position || !ui_tree_->set_handle_text) {
        return;
    }

    uint64_t root = kInvalidNodeHandle;
    uint64_t canvas = kInvalidNodeHandle;
    uint64_t lbl = kInvalidNodeHandle;
    std::string prev_text;
    {
        std::lock_guard lock(mutex_);
        root = active_game_root_;
        canvas = ghost_hud_canvas_;
        lbl = ghost_hud_label_;
        prev_text = last_hud_text_;
    }
    if (root == kInvalidNodeHandle || !ui_tree_->is_handle_valid(root)) return;

    std::ostringstream oss;
    oss << pace.ghost_label << "  "
        << (pace.score_delta >= 0 ? "+" : "") << pace.score_delta
        << "  (EX " << (pace.ex_delta >= 0 ? "+" : "") << pace.ex_delta << ")";
    const std::string text = oss.str();

    if (canvas == kInvalidNodeHandle || !ui_tree_->is_handle_valid(canvas)) {
        ArkUiVisibleRect vr{};
        if (!ui_tree_->get_visible_rect(&vr)) return;
        const float box_w = 290.0f;
        const float box_h = 38.0f;
        const float bx = vr.origin_x + vr.width - box_w - 20.0f;
        const float by = vr.origin_y + vr.height - box_h - 86.0f;

        canvas = ui_tree_->create_draw_node(kMetadata.id, root, 95);
        if (canvas == kInvalidNodeHandle) return;
        (void)ui_tree_->draw_solid_rect(canvas, bx, by, box_w, box_h, 14, 18, 30, 185);
        (void)ui_tree_->draw_rect(canvas, bx, by, box_w, box_h, 1.5f, 110, 210, 255, 200);
        lbl = ui_tree_->create_label(kMetadata.id, canvas, text.c_str(), 0.50f, 2);
        if (lbl != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(lbl, bx + box_w * 0.5f, by + box_h * 0.5f);
        }
        std::lock_guard lock(mutex_);
        ghost_hud_canvas_ = canvas;
        ghost_hud_label_ = lbl;
        last_hud_text_ = text;
        return;
    }

    if (text != prev_text && lbl != kInvalidNodeHandle && ui_tree_->is_handle_valid(lbl)) {
        (void)ui_tree_->set_handle_text(lbl, text.c_str());
        std::lock_guard lock(mutex_);
        last_hud_text_ = text;
    }
}

} // namespace ark_replay_ext
