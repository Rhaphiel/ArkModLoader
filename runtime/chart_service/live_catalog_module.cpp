#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "chart_service/live_catalog_service.hpp"
#include "game/resolved_bindings.hpp"
#include "generated/live_catalog_deps.generated.hpp"

namespace ark::runtime {
namespace {

class LiveCatalogModule final : public LiveCatalogModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        if (ctx.has_rtti() && deps().vfs_facet) {
            live_catalog_ = std::make_unique<LiveCatalogService>(
                &deps().vfs_facet->vfs(),
                deps().catalog,
                deps().custom_chart,
                deps().sandbox_isolation, ctx.logger, ctx.main_thread);
            live_catalog_->set_bindings(ctx.bindings);
            live_catalog_->set_parser_extensions(deps().parser_extension);
            if (auto* scenes = deps().scene_lifecycle) {
                live_catalog_->set_pack_cover_invalidator([scenes] { (void)scenes->purge_texture_cache(); });
            }
            if (auto* events = ctx.events) {
                live_catalog_->set_catalog_invalidator([events](const CatalogInvalidation& inv) {
                    events->publish(CatalogChangedEvent{
                        .revision = inv.revision,
                        .song_ids = inv.song_ids,
                        .pack_ids = inv.pack_ids,
                        .metadata = inv.metadata,
                        .covers = inv.covers,
                        .assets = inv.assets,
                        .song_select = inv.song_select,
                    });
                });
            }
            if (deps().mod_bus_facet) {
                (void)live_catalog_->export_to_mod_bus(deps().mod_bus_facet->mod_bus());
            }
        }
        ctx.publish->provide_service(live_catalog_.get());
        if (ctx.events) {
            subs_.subscribe_raw<FrameTickEvent>(
                *ctx.events,
                [](void* raw, const FrameTickEvent&) {
                    auto* self = static_cast<LiveCatalogModule*>(raw);
                    if (self && self->live_catalog_) self->live_catalog_->on_gl_frame_tick();
                },
                this,
                event_priority::kFrameModule);
            subs_.subscribe<SceneEnterEvent>(*ctx.events, [this](const SceneEnterEvent& ev) {
                if (live_catalog_ && ev.scene.name == "SongSelectScene") {
                    live_catalog_->on_song_select_enter(ev.scene.scene);
                }
            });
            subs_.subscribe<SceneExitPreEvent>(*ctx.events, [this](const SceneExitPreEvent& ev) {
                if (live_catalog_ && ev.scene.name == "SongSelectScene") {
                    live_catalog_->on_song_select_exit(ev.scene.scene);
                }
            });
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (live_catalog_) live_catalog_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!live_catalog_ || ctx.safe_mode || !deps().rtti_facet || !deps().hook_facet) return true;
        if (!(ctx.bindings && ctx.bindings->verified_layout) && ctx.image->base_address() != 0) return false;
        return live_catalog_->install(*ctx.image, deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry());
    }

    void shutdown() override {
        subs_.clear();
        if (live_catalog_) live_catalog_->uninstall();
    }

    std::vector<std::string> provided_capabilities() const override {
        if (!live_catalog_) return {};
        std::vector<std::string> out{"live_catalog"};
        if (live_catalog_->status().hooks_installed) out.emplace_back("live_catalog_hooks");
        if (live_catalog_->native_pack_cover_available()) out.emplace_back("custom_pack_cover_routing");
        if (live_catalog_->native_pack_click_fallback_available()) out.emplace_back("custom_pack_click_fallback");
        return out;
    }

private:
    EventSubscriptionScope subs_;
    std::unique_ptr<LiveCatalogService> live_catalog_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_live_catalog_module() {
    return std::make_unique<LiveCatalogModule>();
}

} // namespace ark::runtime
