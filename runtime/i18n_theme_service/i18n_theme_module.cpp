#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "gameplay_service/gameplay_events.hpp"
#include "generated/i18n_theme_deps.generated.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"

namespace ark::runtime {
namespace {

class I18nThemeModule final : public I18nThemeModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        vfs_hooks_ = deps().vfs;
        if (ctx.has_rtti() && deps().vfs_facet) {
            i18n_theme_ = std::make_unique<I18nThemeService>(
                &deps().vfs_facet->vfs(), vfs_hooks_, deps().ui_tree,
                deps().audio, ctx.logger);
            i18n_theme_->set_asset_reader([this](std::string_view vpath) -> std::optional<std::string> {
                return vfs_hooks_ ? vfs_hooks_->read_effective_string(vpath) : std::nullopt;
            });
            if (auto* scenes = deps().scene_lifecycle) {
                i18n_theme_->set_texture_cache_invalidator([scenes]() -> bool {
                    return scenes->purge_texture_cache();
                });
            }
        }
        ctx.publish->provide_service(i18n_theme_.get());
        if (ctx.events) {
            subs_.subscribe<PostSceneEnterEvent>(*ctx.events, [this](const PostSceneEnterEvent& ev) {
                if (!i18n_theme_ || ev.scene.name == "GameScene") return;
                auto* song_select = deps().song_select;
                const std::string pack_id = (ev.scene.name == "SongSelectScene" && song_select)
                    ? song_select->selected_pack()
                    : std::string{};
                i18n_theme_->on_scene_enter(ev.scene.name, pack_id);
            });
            subs_.subscribe<ChartReadyEvent>(*ctx.events, [this](const ChartReadyEvent& ev) {
                if (i18n_theme_) i18n_theme_->on_scene_enter("GameScene", ev.chart.song_id);
            });
            subs_.subscribe<GameplayExitEvent>(*ctx.events, [this](const GameplayExitEvent& ev) {
                if (ev.exit && ev.exit->scene.active_game && i18n_theme_) {
                    i18n_theme_->on_gameplay_exit();
                }
            });
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (i18n_theme_) i18n_theme_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    bool install_hooks(RuntimeContext&) override {
        if (!i18n_theme_ || !deps().rtti_facet || !deps().hook_facet) return true;
        auto* bus = deps().mod_bus_facet ? &deps().mod_bus_facet->mod_bus() : nullptr;
        return i18n_theme_->install(
            deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(), bus);
    }

    void shutdown() override {
        subs_.clear();
        if (i18n_theme_) {
            i18n_theme_->set_texture_cache_invalidator({});
            i18n_theme_->uninstall();
        }
    }

    std::vector<std::string> provided_capabilities() const override {
        if (i18n_theme_ && i18n_theme_->is_ready()) {
            return {"i18n", "theme"};
        }
        return {};
    }

private:
    EventSubscriptionScope subs_;
    IVfsPort* vfs_hooks_ = nullptr;
    std::unique_ptr<I18nThemeService> i18n_theme_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_i18n_theme_module() {
    return std::make_unique<I18nThemeModule>();
}

} // namespace ark::runtime
