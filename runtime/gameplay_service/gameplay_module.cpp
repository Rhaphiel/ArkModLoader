#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "audio_service/audio_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "vfs_service/vfs_port.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "game/resolved_bindings.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_c_abi_bridge.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "generated/gameplay_deps.generated.hpp"
#include "host/generated/ark_gameplay_events.generated.hpp"

namespace ark::runtime {
namespace {

using JudgementGate = GameplayContext::JudgementGate;
constexpr std::string_view kJudgementHookOwner = "ark:gameplay_judgement";

template <JudgementGate Gate>
struct JudgementHook {
    using Service = GameplayContext;
    template <typename... Args>
    static void invoke(GameplayContext* game, void (*next)(void*, Args...), void* self, Args... args) {
        const void* score = Gate == JudgementGate::Score ? self : nullptr;
        if (next && (!game || !game->suppresses_judgement(Gate, score))) next(self, args...);
    }
};

struct HitSoundHook {
    using Service = GameplayContext;
    static int32_t invoke(GameplayContext* game, int32_t (*next)(void*, int32_t, int32_t, int32_t, int32_t),
                          void* manager, int32_t effect, int32_t time, int32_t mode, int32_t flags) {
        // Stock Tap, Hold and Arc hit effects occupy the first three AudioManager effect IDs.
        if (game && effect >= 0 && effect <= 2 && game->suppresses_judgement(JudgementGate::HitSfx)) return -1;
        return next ? next(manager, effect, time, mode, flags) : -1;
    }
};

using JudgePool = core::TrampolineSlotPool<JudgementHook<JudgementGate::Score>,
                                          void(void*, void*, int32_t, int32_t, int32_t, int32_t)>;
using MissPool = core::TrampolineSlotPool<JudgementHook<JudgementGate::Score>, void(void*, void*, int32_t)>;
using BurstPool = core::TrampolineSlotPool<JudgementHook<JudgementGate::Burst>, void(void*, void*, int32_t, void*)>;
using SustainPool = core::TrampolineSlotPool<JudgementHook<JudgementGate::Burst>, void(void*, void*, void*)>;
using HitSoundPool = core::TrampolineSlotPool<HitSoundHook, int32_t(void*, int32_t, int32_t, int32_t, int32_t)>;

struct ArcClipHook {
    using Service = GameplayContext;
    static void invoke(GameplayContext* game, void (*next)(void*), void* render) {
        if (game) game->capture_arc_mesh_start(render);
        if (next) next(render);
    }
};
using ArcClipPool = core::TrampolineSlotPool<ArcClipHook, void(void*)>;

struct GameSceneInitHook {
    using Service = GameplayContext;
    static bool invoke(GameplayContext* game, bool (*next)(void*), void* scene) {
        if (game) game->on_before_game_scene_init(scene);
        const bool ok = next ? next(scene) : false;
        if (game && ok) game->on_after_game_scene_init(scene);
        return ok;
    }
};
using GameSceneInitPool = core::TrampolineSlotPool<GameSceneInitHook, bool(void*)>;

void copy_fixed_str(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

ArkGameplaySnapshot to_c_snapshot(const LiveGameplayState& st) noexcept {
    ArkGameplaySnapshot out{};
    out.active = st.active ? 1 : 0;
    out.paused = st.paused ? 1 : 0;
    out.finished = st.finished ? 1 : 0;
    out._pad0 = 0;
    out.time_ms = st.time_ms;
    out.hp = st.hp;
    out.score = st.score;
    out.combo = st.combo;
    out.max_pure = st.max_pure;
    out.pure = st.pure;
    out.far = st.far;
    out.lost = st.lost;
    return out;
}

class GameplayModule;

class GameplayModule final : public GameplayModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        events_ = ctx.events;
        summary_ = ctx.summary;
        safe_mode_ = ctx.safe_mode;
        verified_layout_ = ctx.bindings && ctx.bindings->verified_layout;
        module_bindings_ready_ = ctx.is_module_binding_ready("gameplay");
        no_fail_bindings_ready_ = ctx.is_capability_binding_ready("gameplay", "gameplay_no_fail");
        camera_bindings_ready_ = ctx.is_capability_binding_ready("gameplay", "gameplay_camera");
        track_mesh_3d_bindings_ready_ = ctx.is_capability_binding_ready("gameplay", "track_mesh_3d");
        track_lanes_bindings_ready_ = ctx.is_capability_binding_ready("gameplay", "track_lanes");
        track_touches_bindings_ready_ = ctx.is_capability_binding_ready("gameplay", "track_touches");
        preview_bindings_ready_ = ctx.is_capability_binding_ready("gameplay", "gameplay_preview");
        judgement_bindings_ready_ = ctx.is_capability_binding_ready("gameplay", "custom_note_judgement");

        auto* cocos = deps().ui_bridge;
        ui_bridge_available_ = (cocos != nullptr);
        draw_node_supported_ = (cocos != nullptr && cocos->supports_draw_node());
        auto* iso = deps().sandbox_isolation;
        scene_delegates_ = deps().scene_delegate_registry;
        touch_router_ = deps().touch_router;
        note_pipeline_ = deps().note_pipeline;

        gameplay_ctx_ = std::make_unique<GameplayContext>(cocos, iso, ctx.logger);
        gameplay_ctx_->set_bindings(ctx.bindings);
        if (ctx.image) {
            gameplay_ctx_->bind_game_image(*ctx.image);
        }

        if (ctx.has_rtti() && deps().rtti_facet) {
            const auto& rtti = deps().rtti_facet->rtti_resolver();
            // Bind pristine `.text` signatures in Phase 1 (on_init) BEFORE Phase 2 inline hooks run.
            if (verified_layout_ && preview_bindings_ready_) {
                gameplay_ctx_->bind_visual_vtables(rtti);
                gameplay_ctx_->bind_rewind_runtime(*ctx.image, rtti);
                gameplay_ctx_->bind_hot_rebuild_runtime(*ctx.image, rtti);
            }
            if (verified_layout_ && judgement_bindings_ready_) {
                gameplay_ctx_->bind_judgement_runtime(*ctx.image);
            }
            gameplay_ctx_->bind_vfs(deps().vfs);
            gameplay_ctx_->bind_touch_router(touch_router_);
            gameplay_ctx_->bind_note_vtables(rtti);
            if (verified_layout_ && module_bindings_ready_ && note_pipeline_) {
                gameplay_ctx_->bind_note_pipeline(note_pipeline_);
            }
        }
        if (auto* cp = deps().chart_pipeline) {
            gameplay_ctx_->bind_chart_pipeline(cp);
        }
        if (auto* tm = deps().gameplay_timing) {
            gameplay_ctx_->bind_timing(tm);
        }
        if (auto* tel = deps().telemetry) {
            tel->set_finish_listener([this](void* scene_ptr, bool is_early_or_lost) {
                handle_game_scene_finish(scene_ptr, is_early_or_lost);
            });
        }

        ctx.publish->provide_service(gameplay_ctx_.get());
        ctx.publish->provide_service(static_cast<IGameplayActiveProbe*>(gameplay_ctx_.get()));
        ctx.publish->provide_port<IGameplayPort>(gameplay_ctx_.get());
        ctx.publish->provide_port<ILiveChartPort>(gameplay_ctx_.get());
        ctx.publish->provide_port<IGameplaySandboxPort>(gameplay_ctx_.get());

        scene_delegates_->register_scene_delegate(
            "GameScene",
            [this](void* scene_ptr) -> bool {
                return gameplay_ctx_ && scene_ptr && scene_ptr == gameplay_ctx_->active_scene();
            },
            [this](const RuntimeSceneEvent& ev) {
                handle_game_scene_exit(ev);
            });
        if (ctx.events) {
            subs_.subscribe<SceneInitEvent>(*ctx.events, [this](const SceneInitEvent& ev) {
                if (ev.scene.name == "GameScene" && gameplay_ctx_ && ev.scene.scene) {
                    gameplay_ctx_->attach_game_scene(ev.scene.scene);
                    gameplay_ctx_->mark_game_scene_initialized(ev.scene.scene);
                    notify_chart_ready_if_needed(ev.scene.scene, ev.scene.root);
                }
            });
            subs_.subscribe<SceneEnterEvent>(*ctx.events, [this](const SceneEnterEvent& ev) {
                if (ev.scene.active_game && gameplay_ctx_ && ev.scene.scene) {
                    gameplay_ctx_->attach_game_scene(ev.scene.scene);
                    if (ev.scene.initialized) gameplay_ctx_->mark_game_scene_initialized(ev.scene.scene);
                    gameplay_ctx_->mark_gameplay_entered(ev.scene.scene);
                }
            });
            subs_.subscribe<PostSceneEnterEvent>(*ctx.events, [this](const PostSceneEnterEvent& ev) {
                if (ev.scene.active_game && ev.scene.scene) {
                    notify_chart_ready_if_needed(ev.scene.scene, ev.scene.root);
                }
            });
            subs_.subscribe<PostFrameEvent>(*ctx.events, [this](const PostFrameEvent&) {
                if (gameplay_ctx_) gameplay_ctx_->refresh_track_lane_meshes();
            });
            subs_.subscribe_raw<FrameTickEvent>(
                *ctx.events,
                [](void* raw, const FrameTickEvent&) {
                    auto* self = static_cast<GameplayModule*>(raw);
                    if (!self || !self->gameplay_ctx_) return;
                    self->gameplay_ctx_->tick_pending_sandbox();
                    self->gameplay_ctx_->tick_custom_note_deadlines();
                    if (self->gameplay_ctx_->is_active() && self->gameplay_frame_ch_.bound()) {
                        const auto live_st = self->gameplay_ctx_->read_state();
                        self->gameplay_frame_ch_.publish(GameplayFrameEvent{&live_st});
                    }
                },
                this,
                event_priority::kFrameModule);
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (gameplay_ctx_) gameplay_ctx_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (gameplay_ctx_) {
                    gameplay_ctx_->remove_track_lanes_for_mod(ev.mod_id);
                    gameplay_ctx_->remove_track_meshes_3d_for_mod(ev.mod_id);
                }
            }, ctx.mod_unload_priority());
        }

        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!ctx.has_rtti()) return true;
        if (verified_layout_ && !safe_mode_ && ctx.inline_hooks_available && deps().hook_facet) {
            install_judgement_hooks(ctx, deps().hook_facet->hook_registry());
        }
        if (verified_layout_ && !safe_mode_ && deps().rtti_facet && deps().hook_facet) {
            auto& reg = deps().hook_facet->hook_registry();
            const size_t init_slot = gameplay_ctx_->resolved_bindings().gameplay.game_scene_init_slot;
            if (reg.is_vtable_hooking_available() && init_slot > 0) {
                if (const auto* gs = deps().rtti_facet->rtti_resolver().find_class("GameScene");
                    gs && gs->vtable_vaddr != 0 && init_slot < gs->vfunc_count()) {
                    auto lease = GameSceneInitPool::acquire(gameplay_ctx_.get());
                    if (lease) {
                        auto** slot_va = reinterpret_cast<void**>(gs->vtable_vaddr + init_slot * sizeof(void*));
                        ArkHookResult res{};
                        if (reg.hook_vtable_slot(kJudgementHookOwner, slot_va, lease.fn_ptr(), 20, &res, lease.next_slot_sink())) {
                            judgement_registry_ = &reg;
                            judgement_hooks_.push_back(res.handle);
                            gs_init_hook_ = std::move(lease);
                        }
                    }
                }
            }
        }

        const bool touch_consumer_ready =
            track_lanes_bindings_ready_ || track_touches_bindings_ready_ || judgement_bindings_ready_;
        if (verified_layout_ && module_bindings_ready_ && touch_consumer_ready &&
            touch_router_ && summary_ && summary_->health("touch")) {
            ForwardedTouchObserver obs{};
            obs.user_data = this;
            obs.callback = [](ArkTrackTouchPhase phase, int64_t touch_id, float x, float y, void* ud) {
                auto* m = static_cast<GameplayModule*>(ud);
                if (!m) return;
                if (m->gameplay_ctx_) m->gameplay_ctx_->record_track_touch(phase, touch_id, x, y);
                if (m->events_) {
                    m->events_->publish(TouchSampleEvent{phase, touch_id, x, y});
                }
            };
            track_touch_ok_ = touch_router_->set_forwarded_touch_observer(obs);
            GameplayTouchFilter tf{};
            tf.user_data = this;
            tf.intercept = [](ArkTrackTouchPhase phase, int count, const int64_t* ids,
                              const float* dxs, const float* dys, uint64_t* out_mask, void* ud) {
                auto* m = static_cast<GameplayModule*>(ud);
                if (m && m->gameplay_ctx_) {
                    m->gameplay_ctx_->intercept_gameplay_touches(phase, count, ids, dxs, dys, out_mask);
                }
            };
            tf.pre_forward = [](ArkTrackTouchPhase phase, void* ud) {
                auto* m = static_cast<GameplayModule*>(ud);
                if (m && m->gameplay_ctx_) {
                    m->gameplay_ctx_->pre_forward_gameplay_touch(phase);
                }
            };
            tf.post_forward = [](ArkTrackTouchPhase phase, void* ud) {
                auto* m = static_cast<GameplayModule*>(ud);
                if (m && m->gameplay_ctx_) {
                    m->gameplay_ctx_->post_forward_gameplay_touch(phase);
                }
            };
            (void)touch_router_->set_gameplay_touch_filter(tf);
        }

        publish_capability_flags(ctx);

        if (verified_layout_ && module_bindings_ready_ && judgement_bindings_ready_ &&
            note_pipeline_ && deps().rtti_facet && deps().hook_facet) {
            (void)note_pipeline_->install_long_note_hooks(
                deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(),
                [this](StockNoteKind kind, void* logic_note, int32_t time_ms) {
                    if (gameplay_ctx_) {
                        gameplay_ctx_->handle_custom_long_note_continuation(kind, logic_note, time_ms);
                    }
                },
                ctx.logger);
        }
        if (verified_layout_ && module_bindings_ready_ && gameplay_ctx_ && summary_ && summary_->health("telemetry")) {
            gameplay_ctx_->bind_auxiliary_services(deps().audio, deps().telemetry);
        }
        if (c_abi_bridge_) {
            c_abi_bridge_->update_geometry_gates(
                is_camera_active(), is_track_lanes_active(), is_track_mesh_3d_active(), is_track_touches_active());
        }
        return true;
    }

    void on_runtime_ready(RuntimeContext& ctx) override {
        launch_source_ = deps().gameplay_launch_source;
        if (!deps().mod_bus_facet || !ctx.publish) return;

        publish_capability_flags(ctx);

        bus_ = &deps().mod_bus_facet->mod_bus();
        GameplayCAbiBridgeConfig bcfg{};
        bcfg.gameplay = gameplay_ctx_.get();
        bcfg.timing = deps().gameplay_timing;
        bcfg.telemetry = deps().telemetry;
        bcfg.note_pipeline = note_pipeline_ ? note_pipeline_ : deps().note_pipeline;
        bcfg.cocos_bridge = deps().ui_bridge;
        bcfg.isolator = deps().sandbox_isolation;
        bcfg.launch_source = launch_source_;
        bcfg.camera_enabled = is_camera_active();
        bcfg.track_lanes_enabled = is_track_lanes_active();
        bcfg.track_mesh_3d_enabled = is_track_mesh_3d_active();
        bcfg.track_touch_ok = is_track_touches_active();
        bcfg.geometry_enabled = bcfg.camera_enabled || bcfg.track_lanes_enabled || bcfg.track_mesh_3d_enabled;
        c_abi_bridge_ = std::make_unique<GameplayCAbiBridge>(std::move(bcfg));
        (void)c_abi_bridge_->export_to_mod_bus(*bus_);
        ctx.publish->provide_service(c_abi_bridge_.get());

        if (ctx.events) {
            gameplay_frame_ch_ = ctx.events->bind_channel<GameplayFrameEvent>();
            c_abi_subs_.subscribe<SceneEnterEvent>(*ctx.events, [this](const SceneEnterEvent& ev) {
                if (ev.scene.active_game) publish_active_game_scene(true, ev.scene.root);
            });
            c_abi_subs_.subscribe<SceneExitEvent>(*ctx.events, [this](const SceneExitEvent& ev) {
                if (ev.scene.active_game) publish_active_game_scene(false, ev.scene.root);
            });
            c_abi_subs_.subscribe<ChartReadyEvent>(*ctx.events, [this](const ChartReadyEvent& ev) {
                publish_chart_ready(ev.chart);
            });
            c_abi_subs_.subscribe<GameplayFrameEvent>(*ctx.events, [this](const GameplayFrameEvent& ev) {
                if (ev.state) publish_gameplay_frame(*ev.state);
            });
            c_abi_subs_.subscribe<NoteJudgedBusEvent>(*ctx.events, [this](const NoteJudgedBusEvent& ev) {
                if (ev.note && ev.telemetry) publish_note_judged(*ev.note, *ev.telemetry);
            });
            c_abi_subs_.subscribe<TouchSampleEvent>(*ctx.events, [this](const TouchSampleEvent& ev) {
                publish_touch_sample(ev.phase, ev.touch_id, ev.x, ev.y);
            });
            c_abi_subs_.subscribe<GameplayExitEvent>(*ctx.events, [this](const GameplayExitEvent& ev) {
                if (ev.exit) publish_gameplay_exit(*ev.exit);
            });
            c_abi_subs_.subscribe<SettleGameplayEvent>(*ctx.events, [this](const SettleGameplayEvent& ev) {
                if (ev.exit) publish_settle_gameplay(*ev.exit);
            });
        }
    }

    void shutdown() override {
        if (note_pipeline_) note_pipeline_->set_pre_render_arc_hook({});
        if (judgement_registry_) {
            for (auto handle : judgement_hooks_) judgement_registry_->unhook(handle, kJudgementHookOwner);
            judgement_hooks_.clear();
            judgement_registry_ = nullptr;
            gameplay_ctx_->bind_judgement_gates(0);
            judge_hook_.release();
            miss_hook_.release();
            burst_hook_.release();
            sustain_hook_.release();
            hit_sound_hook_.release();
            arc_clip_hook_.release();
            gs_init_hook_.release();
            gameplay_ctx_->bind_arc_segment_set_start(nullptr);
            arc_rewind_ready_ = false;
        }
        if (auto* tel = deps().telemetry) {
            tel->set_finish_listener({});
        }
        if (gameplay_ctx_) gameplay_ctx_->clear_gauge_override();
        gameplay_frame_ch_ = {};
        c_abi_subs_.clear();
        if (c_abi_bridge_) c_abi_bridge_->unexport();
        bus_ = nullptr;
        events_ = nullptr;
        subs_.clear();
        if (scene_delegates_) {
            scene_delegates_->unregister_scene_delegate("GameScene");
            scene_delegates_ = nullptr;
        }
        if (touch_router_) {
            (void)touch_router_->set_forwarded_touch_observer({});
            (void)touch_router_->set_gameplay_touch_filter({});
            touch_router_ = nullptr;
        }
        launch_source_ = nullptr;
    }

    std::vector<std::string> provided_capabilities() const override {
        std::vector<std::string> out;
        for (const auto& eval : evaluate_all_capabilities()) {
            if (eval.ready) out.push_back(eval.capability);
        }
        return out;
    }

    std::vector<CapabilityRuntimeEvaluation> capability_diagnostics() const override {
        return evaluate_all_capabilities();
    }

private:
    void install_judgement_hooks(RuntimeContext& ctx, core::NativeHookRegistry& registry) {
        auto attach = [&](bool ready, const core::VerifiedEntry& target, auto lease, auto& stored) {
            ArkHookResult hook{};
            if (!ready || !lease ||
                !registry.hook_inline_verified(kJudgementHookOwner, target, lease.fn_ptr(), 50, &hook, lease.next_slot_sink())) return false;
            stored = std::move(lease);
            judgement_hooks_.push_back(hook.handle);
            return true;
        };
        judgement_registry_ = &registry;
        using G = bindings::GameplaySeams;
        using N = bindings::NotePipelineSignatures;
        auto* game = gameplay_ctx_.get();
        const bool score = ctx.is_capability_binding_ready("gameplay", "gameplay_score_suppression");
        const bool burst = ctx.is_capability_binding_ready("gameplay", "gameplay_burst_suppression");
        const bool sound = ctx.is_capability_binding_ready("gameplay", "gameplay_hit_sfx_suppression");
        const bool judge = attach(score, N::kScoreStateRegisterJudge, JudgePool::acquire(game), judge_hook_);
        const bool miss = attach(score, N::kScoreStateRegisterMiss, MissPool::acquire(game), miss_hook_);
        const bool hit = attach(burst, G::kJudgementBurst, BurstPool::acquire(game), burst_hook_);
        const bool sustain = attach(burst, G::kSustainBurst, SustainPool::acquire(game), sustain_hook_);
        const bool sfx = attach(sound, G::kPlayHitSfx, HitSoundPool::acquire(game), hit_sound_hook_);
        if (ctx.is_capability_binding_ready("gameplay", "gameplay_arc_mesh_rewind")) {
            const auto set_start = registry.resolve_verified_entry(G::kArcSegmentSetStart);
            arc_rewind_ready_ = set_start && attach(true, G::kRenderArcClip, ArcClipPool::acquire(game), arc_clip_hook_);
            if (arc_rewind_ready_) {
                game->bind_arc_segment_set_start(reinterpret_cast<GameplayContext::ArcSegmentSetStartFn>(*set_start));
                if (note_pipeline_) {
                    note_pipeline_->set_pre_render_arc_hook([game](void* render) { game->capture_arc_mesh_start(render); });
                }
            }
        }
        game->bind_judgement_gates(static_cast<uint8_t>(
            (judge && miss ? static_cast<uint8_t>(JudgementGate::Score) : 0) |
            (hit && sustain ? static_cast<uint8_t>(JudgementGate::Burst) : 0) |
            (sfx ? static_cast<uint8_t>(JudgementGate::HitSfx) : 0)));
    }

    [[nodiscard]] bool has_scene_hooks() const noexcept {
        return summary_ && summary_->counter("scene_hooks") > 0;
    }

    [[nodiscard]] CapabilityRuntimeEvaluation eval_gameplay_preview() const {
        CapabilityRuntimeEvaluation ev{"gameplay_preview", false, {}, {}};
        if (!verified_layout_) ev.missing_prerequisites.emplace_back("runtime:verified_layout");
        ev.ready = !safe_mode_ && verified_layout_ && module_bindings_ready_ && preview_bindings_ready_;
        return ev;
    }

    [[nodiscard]] CapabilityRuntimeEvaluation eval_gameplay_camera() const {
        CapabilityRuntimeEvaluation ev{"gameplay_camera", false, {}, {}};
        if (!verified_layout_) ev.missing_prerequisites.emplace_back("runtime:verified_layout");
        if (!has_scene_hooks()) ev.missing_prerequisites.emplace_back("runtime:scene_hooks");
        if (!ui_bridge_available_) ev.missing_prerequisites.emplace_back("runtime:ui_bridge");
        ev.ready = !safe_mode_ && verified_layout_ && has_scene_hooks() && ui_bridge_available_ &&
                   module_bindings_ready_ && camera_bindings_ready_;
        return ev;
    }

    [[nodiscard]] CapabilityRuntimeEvaluation eval_track_mesh_3d() const {
        CapabilityRuntimeEvaluation ev{"track_mesh_3d", false, {}, {}};
        if (!verified_layout_) ev.missing_prerequisites.emplace_back("runtime:verified_layout");
        if (!has_scene_hooks()) ev.missing_prerequisites.emplace_back("runtime:scene_hooks");
        if (!ui_bridge_available_) ev.missing_prerequisites.emplace_back("runtime:ui_bridge");
        else if (!draw_node_supported_) ev.missing_prerequisites.emplace_back("runtime:draw_node");
        ev.ready = !safe_mode_ && verified_layout_ && has_scene_hooks() && ui_bridge_available_ &&
                   draw_node_supported_ && module_bindings_ready_ && track_mesh_3d_bindings_ready_;
        return ev;
    }

    [[nodiscard]] CapabilityRuntimeEvaluation eval_track_lanes() const {
        CapabilityRuntimeEvaluation ev{"track_lanes", false, {}, {}};
        if (!verified_layout_) ev.missing_prerequisites.emplace_back("runtime:verified_layout");
        if (!has_scene_hooks()) ev.missing_prerequisites.emplace_back("runtime:scene_hooks");
        if (!ui_bridge_available_) ev.missing_prerequisites.emplace_back("runtime:ui_bridge");
        else if (!draw_node_supported_) ev.missing_prerequisites.emplace_back("runtime:draw_node");
        ev.ready = !safe_mode_ && verified_layout_ && has_scene_hooks() && ui_bridge_available_ &&
                   draw_node_supported_ && module_bindings_ready_ && track_lanes_bindings_ready_;
        return ev;
    }

    [[nodiscard]] CapabilityRuntimeEvaluation eval_track_touches() const {
        CapabilityRuntimeEvaluation ev{"track_touches", false, {}, {}};
        if (!verified_layout_) ev.missing_prerequisites.emplace_back("runtime:verified_layout");
        if (!has_scene_hooks()) ev.missing_prerequisites.emplace_back("runtime:scene_hooks");
        if (!ui_bridge_available_) ev.missing_prerequisites.emplace_back("runtime:ui_bridge");
        else if (!draw_node_supported_) ev.missing_prerequisites.emplace_back("runtime:draw_node");
        if (!track_touch_ok_) ev.missing_prerequisites.emplace_back("runtime:touch_observer");
        ev.ready = !safe_mode_ && verified_layout_ && has_scene_hooks() && ui_bridge_available_ &&
                   draw_node_supported_ && track_touch_ok_ && module_bindings_ready_ &&
                   track_touches_bindings_ready_;
        return ev;
    }

    [[nodiscard]] CapabilityRuntimeEvaluation eval_custom_note_judgement() const {
        CapabilityRuntimeEvaluation ev{"custom_note_judgement", false, {}, {}};
        if (!verified_layout_) ev.missing_prerequisites.emplace_back("runtime:verified_layout");
        if (!(gameplay_ctx_ && gameplay_ctx_->has_judgement_runtime())) {
            ev.missing_prerequisites.emplace_back("runtime:judgement_runtime");
        }
        if (!(note_pipeline_ && note_pipeline_->long_note_hooks_installed())) {
            ev.missing_prerequisites.emplace_back("runtime:long_note_hooks");
        }
        if (!track_touch_ok_) ev.missing_prerequisites.emplace_back("runtime:touch_observer");
        ev.ready = !safe_mode_ && verified_layout_ && module_bindings_ready_ && judgement_bindings_ready_ &&
                   gameplay_ctx_ && gameplay_ctx_->has_judgement_runtime() &&
                   note_pipeline_ && note_pipeline_->long_note_hooks_installed() && track_touch_ok_;
        return ev;
    }

    [[nodiscard]] std::vector<CapabilityRuntimeEvaluation> evaluate_all_capabilities() const {
        return {
            eval_custom_note_judgement(),
            eval_gameplay_camera(),
            CapabilityRuntimeEvaluation{"gameplay_no_fail",
                                        !safe_mode_ && verified_layout_ && has_scene_hooks() && no_fail_bindings_ready_,
                                        {}, {}},
            CapabilityRuntimeEvaluation{"gameplay_score_suppression",
                                        gameplay_ctx_ && gameplay_ctx_->has_judgement_gate(JudgementGate::Score), {}, {}},
            CapabilityRuntimeEvaluation{"gameplay_burst_suppression",
                                        gameplay_ctx_ && gameplay_ctx_->has_judgement_gate(JudgementGate::Burst), {}, {}},
            CapabilityRuntimeEvaluation{"gameplay_hit_sfx_suppression",
                                        gameplay_ctx_ && gameplay_ctx_->has_judgement_gate(JudgementGate::HitSfx), {}, {}},
            CapabilityRuntimeEvaluation{"gameplay_arc_mesh_rewind", arc_rewind_ready_, {}, {}},
            eval_gameplay_preview(),
            eval_track_lanes(),
            eval_track_mesh_3d(),
            eval_track_touches(),
        };
    }

    [[nodiscard]] bool is_camera_active() const noexcept { return eval_gameplay_camera().ready; }
    [[nodiscard]] bool is_track_mesh_3d_active() const noexcept { return eval_track_mesh_3d().ready; }
    [[nodiscard]] bool is_track_lanes_active() const noexcept { return eval_track_lanes().ready; }
    [[nodiscard]] bool is_track_touches_active() const noexcept { return eval_track_touches().ready; }

    void publish_capability_flags(RuntimeContext& ctx) const {
        if (!ctx.publish) return;
        ctx.publish->set_flag("gameplay_camera_available", is_camera_active());
        ctx.publish->set_flag("track_mesh_3d_available", is_track_mesh_3d_active());
        ctx.publish->set_flag("track_lanes_available", is_track_lanes_active());
        ctx.publish->set_flag("track_touch_ok", is_track_touches_active());
    }
    void notify_chart_ready_if_needed(void* scene_ptr, ArkNodeHandle root) {
        if (!scene_ptr || !gameplay_ctx_ || chart_services_notified_scene_ == scene_ptr) return;
        const auto chart = gameplay_ctx_->chart_identity();
        if (chart.song_id.empty()) return;
        chart_services_notified_scene_ = scene_ptr;
        const RuntimeChartEvent event{scene_ptr, root, chart.song_id, chart.difficulty,
                                      gameplay_ctx_->chart_revision()};
        if (events_) events_->publish(ChartReadyEvent{event});
    }

    static bool is_native_survival_gauge(int32_t gauge_type) noexcept {
        return gauge_type == 2 || (gauge_type >= 6 && gauge_type <= 13);
    }

    PlayResultInfo build_play_result(const LiveGameplayState& state,
                                     const GameplayChartIdentity& chart,
                                     bool forced_lost) const {
        std::string last_song_id;
        int32_t last_difficulty = -1;
        if (launch_source_) {
            std::tie(last_song_id, last_difficulty) = launch_source_->last_launched_song();
        }
        int32_t gauge_type = 0;
        if (gameplay_ctx_) {
            const auto gc = gameplay_ctx_->read_gauge_context();
            if (gc.valid) {
                if (gc.effective_gauge_type >= 0) gauge_type = gc.effective_gauge_type;
                else if (gc.scene_gauge_type >= 0) gauge_type = gc.scene_gauge_type;
            }
        }
        PlayResultInfo res{};
        res.song_id = !chart.song_id.empty() ? chart.song_id : last_song_id;
        res.difficulty = chart.difficulty >= 0 ? chart.difficulty : last_difficulty;
        res.score = state.score;
        res.hp = state.hp;
        res.combo = std::max(state.combo, state.max_combo);
        res.max_pure = state.max_pure;
        res.pure = state.pure;
        res.far = state.far;
        res.lost = state.lost;
        res.gauge_type = gauge_type;
        if (forced_lost) {
            res.cleared = false;
        } else if (is_native_survival_gauge(gauge_type)) {
            res.cleared = state.hp > 0.0f;
        } else {
            res.cleared = state.hp >= 70.0f;
        }
        res.track_lost = !res.cleared;
        return res;
    }

    void handle_game_scene_finish(void* scene_ptr, bool is_early_or_lost) {
        if (!gameplay_ctx_ || !scene_ptr || scene_ptr == settled_game_scene_) return;
        if (gameplay_ctx_->active_scene() != scene_ptr) return;
        const auto state = gameplay_ctx_->read_state();
        const auto chart = gameplay_ctx_->chart_identity();
        if (chart.song_id.empty() && !launch_source_) return;

        auto* telemetry = deps().telemetry;
        const auto telem_snap = telemetry ? telemetry->telemetry() : GameplayTelemetry{};
        const auto result = build_play_result(state, chart, is_early_or_lost);
        settled_game_scene_ = scene_ptr;

        const RuntimeSceneEvent scene_ev{"GameScene", scene_ptr, gameplay_ctx_->scene_handle(), true, true};
        const RuntimeGameExitEvent exit_ev{
            scene_ev,
            &state,
            &telem_snap,
            &result,
            chart.song_id,
            chart.difficulty};
        if (events_) {
            events_->publish(SettleGameplayEvent{&exit_ev});
        }
    }

    void handle_game_scene_exit(const RuntimeSceneEvent& ev) {
        if (!gameplay_ctx_) return;
        if (ev.scene && ev.scene == chart_services_notified_scene_) {
            chart_services_notified_scene_ = nullptr;
        }
        const bool already_settled = (ev.scene && ev.scene == settled_game_scene_);
        if (already_settled) {
            settled_game_scene_ = nullptr;
        }
        auto* telemetry = deps().telemetry;
        auto* timing = deps().gameplay_timing;

        std::optional<LiveGameplayState> state;
        std::optional<GameplayTelemetry> telem_snap;
        std::optional<PlayResultInfo> result;
        GameplayChartIdentity chart;
        if (ev.active_game) {
            state = gameplay_ctx_->read_state();
            telem_snap = telemetry ? telemetry->telemetry() : GameplayTelemetry{};
            chart = gameplay_ctx_->chart_identity();
            if (!already_settled && state->finished && ev.scene && (!chart.song_id.empty() || launch_source_)) {
                result = build_play_result(*state, chart, false);
            }
        }
        const RuntimeGameExitEvent exit_ev{
            ev,
            state ? &*state : nullptr,
            telem_snap ? &*telem_snap : nullptr,
            result ? &*result : nullptr,
            chart.song_id,
            chart.difficulty};
        if (events_) {
            events_->publish(GameplayExitEvent{&exit_ev});
            if (!already_settled || result.has_value()) {
                events_->publish(SettleGameplayEvent{&exit_ev});
            }
        }
        if (ev.scene) {
            if (telemetry) telemetry->clear_active_scene(ev.scene);
            gameplay_ctx_->detach_game_scene(ev.scene);
        }
        if (timing) timing->detach_scene(ev.scene);
    }

    void publish_chart_ready(const RuntimeChartEvent& ev) {
        if (!bus_) return;
        ArkGameplayChartReadyEvent cev{};
        cev.root_node_handle = ev.root;
        cev.chart_revision = ev.revision;
        cev.difficulty = ev.difficulty;
        copy_fixed_str(cev.song_id, sizeof(cev.song_id), ev.song_id);
        (void)idl::publish_chart_ready(*bus_, cev);
    }

    void publish_gameplay_frame(const LiveGameplayState& state) {
        if (!bus_) return;
        ArkGameplayFrameEvent fev{};
        fev.snapshot = to_c_snapshot(state);
        (void)idl::publish_gameplay_frame(*bus_, fev);
    }

    void publish_note_judged(const NoteJudgedEvent& ev, const GameplayTelemetry& stats) {
        if (!c_abi_bridge_ && !bus_) return;
        ArkNoteJudgedInfo info{};
        info.judge_type = ev.judge_type;
        info.early_late = ev.early_late;
        info.note_kind = static_cast<uint8_t>(ev.note_kind);
        info.has_timing_delta = ev.has_timing_delta ? 1 : 0;
        info.note_id = ev.note_id;
        info.timing_group = ev.timing_group;
        info.note_time_ms = ev.note_time_ms;
        info.note_end_ms = ev.note_end_ms;
        info.hit_time_ms = ev.hit_time_ms;
        info.delta_ms = ev.delta_ms;
        info.lane = ev.lane;
        info.x = ev.x;
        info.y = ev.y;
        info.mean_delta_ms = stats.mean_delta_ms;
        info.unstable_rate = stats.unstable_rate;
        if (c_abi_bridge_) {
            c_abi_bridge_->dispatch_note_judged(info);
        }
        if (bus_) {
            ArkGameplayNoteJudgedEvent nev{};
            nev.note = info;
            if (gameplay_ctx_) {
                nev.snapshot = to_c_snapshot(gameplay_ctx_->read_state());
            }
            (void)idl::publish_note_judged(*bus_, nev);
        }
    }

    void publish_touch_sample(ArkTrackTouchPhase phase, int64_t id, float x, float y) {
        if (!bus_) return;
        ArkGameplayTouchSampleEvent tev{};
        tev.touch_id = id;
        tev.time_ms = (gameplay_ctx_ && gameplay_ctx_->is_active()) ? gameplay_ctx_->read_state().time_ms : 0;
        tev.phase = static_cast<uint32_t>(phase);
        tev.design_x = x;
        tev.design_y = y;
        (void)idl::publish_touch_sample(*bus_, tev);
    }

    void publish_gameplay_exit(const RuntimeGameExitEvent& ev) {
        if (!bus_) return;
        ArkGameplayExitEvent eev{};
        eev.root_node_handle = ev.scene.root;
        if (auto* isolation = deps().sandbox_isolation;
            isolation && isolation->should_force_result_not_saved(ev.chart_song_id)) {
            eev._pad0 |= ARK_GAMEPLAY_EXIT_FLAG_NOT_SAVED;
        }
        if (ev.state) {
            eev.has_final_state = 1;
            eev.final_state = to_c_snapshot(*ev.state);
        }
        if (ev.telemetry) {
            eev.has_telemetry = 1;
            eev.mean_delta_ms = ev.telemetry->mean_delta_ms;
            eev.unstable_rate = ev.telemetry->unstable_rate;
        }
        (void)idl::publish_gameplay_exit(*bus_, eev);
    }

    void publish_settle_gameplay(const RuntimeGameExitEvent& ev) {
        if (!bus_) return;
        ArkGameplaySettleEvent sev{};
        sev.root_node_handle = ev.scene.root;
        sev.active_game = ev.scene.active_game ? 1 : 0;
        sev.chart_difficulty = ev.chart_difficulty;
        copy_fixed_str(sev.chart_song_id, sizeof(sev.chart_song_id), ev.chart_song_id);
        if (ev.result) {
            sev.has_result = 1;
            sev.cleared = ev.result->cleared ? 1 : 0;
            sev.track_lost = ev.result->track_lost ? 1 : 0;
            sev.result_difficulty = ev.result->difficulty;
            sev.score = ev.result->score;
            sev.hp = ev.result->hp;
            sev.max_combo = ev.result->combo;
            sev.max_pure = ev.result->max_pure;
            sev.pure = ev.result->pure;
            sev.far = ev.result->far;
            sev.lost = ev.result->lost;
            copy_fixed_str(sev.result_song_id, sizeof(sev.result_song_id), ev.result->song_id);
        }
        (void)idl::publish_gameplay_settle(*bus_, sev);
    }

    void publish_active_game_scene(bool entering, ArkNodeHandle root) {
        if (!bus_) return;
        ArkGameplayActiveSceneEvent aev{};
        aev.root_node_handle = root;
        aev.active_game = 1;
        if (entering) {
            (void)idl::publish_gameplay_active_enter(*bus_, aev);
        } else {
            (void)idl::publish_gameplay_active_exit(*bus_, aev);
        }
    }

    core::NativeHookRegistry* judgement_registry_ = nullptr;
    std::vector<uint64_t> judgement_hooks_;
    JudgePool::Lease judge_hook_;
    MissPool::Lease miss_hook_;
    BurstPool::Lease burst_hook_;
    SustainPool::Lease sustain_hook_;
    HitSoundPool::Lease hit_sound_hook_;
    ArcClipPool::Lease arc_clip_hook_;
    GameSceneInitPool::Lease gs_init_hook_;
    bool arc_rewind_ready_ = false;
    EventSubscriptionScope subs_;
    EventSubscriptionScope c_abi_subs_;
    TypedEventBus::FastChannel<GameplayFrameEvent> gameplay_frame_ch_;
    TypedEventBus* events_ = nullptr;
    RuntimeHostSummary* summary_ = nullptr;
    core::ModBus* bus_ = nullptr;
    ISceneDelegateRegistryPort* scene_delegates_ = nullptr;
    IGameplayLaunchSourcePort* launch_source_ = nullptr;
    ITouchRouterPort* touch_router_ = nullptr;
    INotePipelinePort* note_pipeline_ = nullptr;
    bool safe_mode_ = false;
    bool verified_layout_ = false;
    bool module_bindings_ready_ = false;
    bool no_fail_bindings_ready_ = false;
    bool camera_bindings_ready_ = false;
    bool track_mesh_3d_bindings_ready_ = false;
    bool track_lanes_bindings_ready_ = false;
    bool track_touches_bindings_ready_ = false;
    bool preview_bindings_ready_ = false;
    bool judgement_bindings_ready_ = false;
    bool ui_bridge_available_ = false;
    bool draw_node_supported_ = false;
    bool track_touch_ok_ = false;
    void* chart_services_notified_scene_ = nullptr;
    void* settled_game_scene_ = nullptr;
    std::unique_ptr<GameplayContext> gameplay_ctx_;
    std::unique_ptr<GameplayCAbiBridge> c_abi_bridge_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_gameplay_module() {
    return std::make_unique<GameplayModule>();
}

} // namespace ark::runtime
