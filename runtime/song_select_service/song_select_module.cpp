#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "game/resolved_bindings.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "generated/song_select_deps.generated.hpp"
#include "song_select_service/song_select_service.hpp"

namespace ark::runtime {
namespace {

bool is_result_scene(std::string_view name) {
    return name == "NormalGameResultScene" ||
           name == "CourseGameResultScene" ||
           name == "WorldGameResultScene" ||
           name == "ParallelGameResultScene";
}

class SongSelectModule final : public SongSelectModuleBase, public IGameplayLaunchSourcePort {
public:
    std::pair<std::string, int32_t> last_launched_song() const override {
        if (!song_select_service_) return {{}, -1};
        const auto last = song_select_service_->last_launched_session();
        return {last.song_id, last.difficulty};
    }

    bool launch_song(std::string_view song_id,
                     int32_t difficulty,
                     int32_t game_mode,
                     std::string* out_error) override {
        if (!song_select_service_) {
            if (out_error) *out_error = "SongSelectService unavailable";
            return false;
        }
        return song_select_service_->launch_song(song_id, difficulty, game_mode, out_error);
    }

    bool launch_song_with_options(std::string_view song_id,
                                  int32_t difficulty,
                                  const GameplayLaunchRequest& request,
                                  std::string* out_error) override {
        if (!song_select_service_) {
            if (out_error) *out_error = "SongSelectService unavailable";
            return false;
        }
        PlayLaunchOptions opts{};
        opts.game_mode = request.game_mode;
        opts.scroll_speed = request.scroll_speed;
        opts.aff_override = request.aff_override;
        opts.title = request.title_override;
        return song_select_service_->launch_song_with_options(song_id, difficulty, opts, out_error);
    }

    int32_t selected_partner() const override {
        return song_select_service_ ? song_select_service_->get_partner() : 0;
    }

    bool on_init(RuntimeContext& ctx) override {
        gameplay_ctx_ = deps().gameplay;
        if (deps().rtti_facet && deps().hook_facet) {
            song_select_service_ = std::make_unique<SongSelectService>(
                *ctx.image, deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(),
                deps().ui_bridge, deps().catalog, ctx.logger);
            song_select_service_->bind_hook_arbitration(deps().hook_arbitration);
            song_select_service_->bind_parser_extensions(deps().parser_extension);
            song_select_service_->bind_history(deps().history);
            song_select_service_->bind_gameplay(gameplay_ctx_);
            song_select_service_->set_retry_launcher(
                [this](std::string_view song_id, int32_t difficulty, int32_t /*game_mode*/, std::string* out_err) -> bool {
                    void* song_ptr = song_select_service_
                        ? song_select_service_->resolve_native_song(song_id)
                        : nullptr;
                    return gameplay_ctx_ && gameplay_ctx_->launch_native_game_scene(song_ptr, difficulty, out_err);
                });
        }
        if (gameplay_ctx_ && ctx.bindings && ctx.bindings->verified_layout) {
            gameplay_ctx_->set_sandbox_launcher(
                [this](std::string_view song_id, int32_t difficulty, bool blank, std::string* out_err) -> bool {
                    if (!blank && song_select_service_ && song_select_service_->is_scene_active()) {
                        return song_select_service_->launch_song(song_id, difficulty, 0, out_err);
                    }
                    void* song_ptr = song_select_service_
                        ? song_select_service_->resolve_native_song(song_id)
                        : nullptr;
                    return gameplay_ctx_ && gameplay_ctx_->launch_native_game_scene(song_ptr, difficulty, out_err, blank);
                });
        }
        ctx.publish->provide_service(song_select_service_.get());
        ctx.publish->provide_port<ISongSelectPort>(song_select_service_.get());
        ctx.publish->provide_port<IGameplayLaunchSourcePort>(this);
        if (ctx.events) {
            subs_.subscribe<SceneInitEvent>(*ctx.events, [this](const SceneInitEvent& ev) {
                if (!song_select_service_ || !ev.scene.scene) return;
                if (ev.scene.name == "SongSelectScene") {
                    song_select_service_->attach_scene(ev.scene.scene, ev.scene.root, true);
                } else if (is_result_scene(ev.scene.name)) {
                    song_select_service_->attach_results_scene(ev.scene.scene, ev.scene.root);
                }
            });
            subs_.subscribe<SceneEnterEvent>(*ctx.events, [this](const SceneEnterEvent& ev) {
                if (!song_select_service_) return;
                if (ev.scene.name == "SongSelectScene" && ev.scene.scene) {
                    song_select_service_->attach_scene(ev.scene.scene, ev.scene.root, ev.scene.initialized);
                } else if (is_result_scene(ev.scene.name) && ev.scene.scene) {
                    song_select_service_->attach_results_scene(ev.scene.scene, ev.scene.root);
                } else if (ev.scene.name == "HiddenSongIntroLayer" || ev.scene.name == "FinaleSongIntroLayer") {
                    (void)song_select_service_->notify_intro_cutscene(ev.scene.name, ev.scene.root);
                }
            });
            subs_.subscribe<SettleGameplayEvent>(*ctx.events, [this](const SettleGameplayEvent& ev) {
                if (ev.exit && ev.exit->result && song_select_service_) {
                    song_select_service_->notify_play_result(*ev.exit->result, ev.exit->result->gauge_type);
                }
            });
            subs_.subscribe<SceneExitEvent>(*ctx.events, [this](const SceneExitEvent& ev) {
                if (!song_select_service_) return;
                if (ev.scene.name == "SongSelectScene") {
                    song_select_service_->detach_scene(ev.scene.scene);
                } else if (is_result_scene(ev.scene.name)) {
                    song_select_service_->detach_results_scene(ev.scene.scene);
                }
            });
            subs_.subscribe<FrameTickEvent>(*ctx.events, [this](const FrameTickEvent&) {
                if (song_select_service_ && song_select_service_->is_scene_active()) {
                    song_select_service_->poll_live_selection();
                }
            });
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (song_select_service_) song_select_service_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
            subs_.subscribe<CatalogChangedEvent>(*ctx.events, [this](const CatalogChangedEvent& ev) {
                if (song_select_service_ && ev.song_select) {
                    song_select_service_->invalidate_song_cache(ev.song_ids);
                }
            });
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!ctx.has_rtti() || !song_select_service_) return true;
        song_select_ok_ = song_select_service_->install();
        if (ctx.summary) ctx.summary->set_health("song_select", song_select_ok_);
        return song_select_ok_;
    }

    void shutdown() override {
        subs_.clear();
        if (song_select_service_) song_select_service_->uninstall();
    }

    std::vector<std::string> provided_capabilities() const override {
        return song_select_ok_ ? std::vector<std::string>{"song_select"} : std::vector<std::string>{};
    }

private:
    EventSubscriptionScope subs_;
    IGameplayPort* gameplay_ctx_ = nullptr;
    std::unique_ptr<SongSelectService> song_select_service_;
    bool song_select_ok_ = false;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_song_select_module() {
    return std::make_unique<SongSelectModule>();
}

} // namespace ark::runtime
