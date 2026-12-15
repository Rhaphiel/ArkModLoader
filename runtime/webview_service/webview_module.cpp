#include <memory>
#include <string>
#include <vector>

#include "generated/webview_deps.generated.hpp"
#include "host/scene_events.hpp"
#include "webview_service/webview_service.hpp"

namespace ark::runtime {
namespace {

class WebViewModule final : public WebviewModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        const std::string mods_root = ctx.base_files_dir.empty() ? std::string{} : (ctx.base_files_dir + "/mods");
        service_ = std::make_unique<WebViewService>(mods_root, ctx.safe_mode, ctx.logger, ctx.main_thread);
        if (deps().vfs_facet) {
            service_->set_vfs_facet(deps().vfs_facet);
        }
        if (deps().mod_bus_facet) {
            (void)service_->export_to_mod_bus(deps().mod_bus_facet->mod_bus());
        }
        if (const auto* binder = ctx.platform_adapters.get<WebViewBinder>(kWebViewBinderKey);
            binder && *binder) {
            (*binder)(*service_, ctx.logger);
        }

        ctx.publish->provide_service(service_.get());
        ctx.publish->provide_port<IWebViewPort>(service_.get());

        if (ctx.events) {
            subs_.subscribe<SceneInitEvent>(
                *ctx.events,
                [this](const SceneInitEvent& ev) {
                    if (service_ && ev.scene.name == "GameScene") {
                        // GameScene::init() finished loading charts/audio inside GameLoadingScene.
                        // Settle ~22 frames (~360ms) so GameLoadingScene completes its native shutter
                        // swap completely hidden behind our sealed mod curtain before revealing gameplay!
                        service_->on_gameplay_ready(22);
                    }
                });

            subs_.subscribe<SceneEnterEvent>(
                *ctx.events,
                [this](const SceneEnterEvent& ev) {
                    if (service_) {
                        service_->on_scene_enter(ev.scene.name, ev.scene.active_game, ev.scene.root,
                                                 ev.scene.initialized);
                    }
                },
                event_priority::kSceneEnterModule);

            subs_.subscribe<SceneExitEvent>(
                *ctx.events,
                [this](const SceneExitEvent& ev) {
                    if (service_) {
                        service_->on_scene_exit(ev.scene.name, ev.scene.active_game, ev.scene.root);
                    }
                },
                event_priority::kSceneExitModule);

            subs_.subscribe<FrameTickEvent>(
                *ctx.events,
                [this](const FrameTickEvent&) {
                    if (service_) {
                        service_->on_frame();
                    }
                });

            subs_.subscribe<ModUnloadEvent>(
                *ctx.events,
                [this](const ModUnloadEvent& ev) {
                    if (service_) {
                        service_->unregister_mod(ev.mod_id);
                    }
                },
                ctx.mod_unload_priority());
        }
        return true;
    }

    void shutdown() override {
        subs_.clear();
        if (service_) service_->shutdown();
    }

    std::vector<std::string> provided_capabilities() const override {
        if (!service_) return {};
        std::vector<std::string> out{"webview_service"};
        if (service_->is_backend_available()) {
            out.emplace_back("webview_platform_backend");
        }
        return out;
    }

private:
    EventSubscriptionScope subs_;
    std::unique_ptr<WebViewService> service_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_webview_module() {
    return std::make_unique<WebViewModule>();
}

} // namespace ark::runtime
