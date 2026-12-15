#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/native_hook_registry.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "generated/audio_deps.generated.hpp"
#include "host/scene_events.hpp"

namespace ark::runtime {
namespace {

class AudioModule final : public AudioModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        const auto* vfs = deps().vfs_facet ? &deps().vfs_facet->vfs() : nullptr;
        fmod_audio_ = std::make_unique<FmodAudioService>(ctx.logger, ctx.main_thread, vfs);
        if (ctx.effective_sandbox_mode) fmod_audio_->set_sandbox_mode(ctx.effective_sandbox_mode());
        fmod_ok_ = fmod_audio_->bind_game_image(*ctx.image);
        if (const auto* binder = ctx.platform_adapters.get<AudioLibraryBinder>(kAudioLibraryBinderKey);
            binder && *binder) {
            fmod_ok_ = (*binder)(*fmod_audio_);
        }
        if (ctx.summary) ctx.summary->set_health("fmod", fmod_ok_);
        ctx.publish->provide_service(fmod_audio_.get());
        ctx.publish->provide_port<IAudioPort>(fmod_audio_.get());
        if (ctx.events) {
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                fmod_audio_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
            subs_.subscribe<SceneEnterEvent>(*ctx.events, [this](const SceneEnterEvent& ev) {
                if (ev.scene.active_game && fmod_audio_) {
                    // Always release mod BGM takeover when entering GameScene so gameplay music plays cleanly
                    // (or stays muted cleanly if entering blank calibration sandbox).
                    fmod_audio_->release_all_bgm_control();
                }
            }, event_priority::kSceneEnterModule);
            subs_.subscribe<PostSceneEnterEvent>(*ctx.events, [this](const PostSceneEnterEvent& ev) {
                if (ev.scene.active_game && fmod_audio_->bgm_override_active() && deps().sandbox_isolation) {
                    deps().sandbox_isolation->latch_chart_not_saved("bgm_source_override");
                }
            });
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (fmod_audio_) fmod_audio_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (ctx.has_rtti() && ctx.inline_hooks_available && fmod_audio_ && deps().hook_facet) {
            (void)fmod_audio_->install_provider_hooks(deps().hook_facet->hook_registry());
        }
        return true;
    }

    void on_runtime_ready(RuntimeContext&) override {
        if (auto* rs = deps().runtime_services_registry) {
            RuntimeServicesAudioOps ops{};
            ops.ctx = fmod_audio_.get();
            ops.play_sfx_file = [](void* ud, const char* path, bool loop, float volume) -> bool {
                auto* audio = static_cast<FmodAudioService*>(ud);
                return audio && path && audio->play_sfx_file(path, loop, volume);
            };
            ops.stop_sfx_file = [](void* ud, const char* path) -> bool {
                auto* audio = static_cast<FmodAudioService*>(ud);
                return audio && path && audio->stop_sfx_file(path);
            };
            ops.set_bgm_source_override = [](void* ud, const char* owner, const char* song, int32_t difficulty,
                                             float rate, const char* path) {
                auto* audio = static_cast<FmodAudioService*>(ud);
                return audio && owner && song &&
                       audio->register_bgm_source_override(owner, song, difficulty, rate, path ? path : "");
            };
            rs->register_audio_ops(ops);
        }
    }

    void on_gl_ready(RuntimeContext& ctx) override {
        if (!fmod_audio_ || !deps().hook_facet) return;
        auto& registry = deps().hook_facet->hook_registry();
        if (registry.is_inline_hooking_available()) {
            (void)fmod_audio_->install_provider_hooks(registry);
        } else if (ctx.safe_mode && registry.is_safe_mode_essential_inline_hooking_available()) {
            (void)fmod_audio_->install_essential_vfs_redirect_hooks(registry);
        }
    }

    void shutdown() override {
        subs_.clear();
        if (fmod_audio_) fmod_audio_->uninstall_provider_hooks();
    }

    std::vector<std::string> provided_capabilities() const override {
        std::vector<std::string> out;
        if (fmod_ok_) out.emplace_back("audio_control");
        if (fmod_audio_ && fmod_audio_->sfx_hook_installed()) {
            out.emplace_back("sfx_path_resolver");
        }
        if (fmod_audio_ && fmod_audio_->scheduled_sfx_hook_installed()) {
            out.emplace_back("scheduled_chart_sfx");
        }
        return out;
    }

private:
    EventSubscriptionScope subs_;
    std::unique_ptr<FmodAudioService> fmod_audio_;
    bool fmod_ok_ = false;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_audio_module() {
    return std::make_unique<AudioModule>();
}

} // namespace ark::runtime
