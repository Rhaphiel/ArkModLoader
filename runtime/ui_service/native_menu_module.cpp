#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "game/resolved_bindings.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "generated/native_menu_deps.generated.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/settings_ui_injector.hpp"

namespace ark::runtime {
namespace {

class NativeMenuModule final : public NativeMenuModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        auto* settings = deps().settings;
        auto* cocos = deps().ui_bridge;
        if (ctx.has_rtti()) {
            auto* vfs = deps().vfs_facet ? &deps().vfs_facet->vfs() : nullptr;
            native_menu_ = std::make_unique<NativeMenuService>(settings, cocos, ctx.logger, vfs);
            native_menu_->set_bindings(ctx.bindings);
        }
        settings_ui_ = std::make_unique<SettingsUiInjector>(
            *settings, *cocos, deps().touch_router, ctx.logger);
        settings_ui_->set_webview_port(deps().web_view);
        if (auto* gp = deps().gameplay) {
            gp->set_blank_sandbox_state_callback([this](bool active) {
                if (native_menu_) native_menu_->set_blank_sandbox_mode(active);
            });
        }
        ctx.publish->provide_service(settings_ui_.get());
        ctx.publish->provide_service(native_menu_.get());
        if (auto* rs = deps().runtime_services_registry) {
            RuntimeServicesSettingsUiOps ui_ops{};
            ui_ops.ctx = this;
            ui_ops.refresh = [](void* ud) -> bool {
                auto* inj = static_cast<NativeMenuModule*>(ud)->settings_ui_.get();
                if (!inj || !inj->is_modal_open()) return false;
                inj->refresh();
                return true;
            };
            ui_ops.go_back = [](void* ud) -> bool {
                auto* inj = static_cast<NativeMenuModule*>(ud)->settings_ui_.get();
                return inj && inj->go_back();
            };
            ui_ops.close = [](void* ud) -> bool {
                auto* inj = static_cast<NativeMenuModule*>(ud)->settings_ui_.get();
                if (!inj || !inj->is_modal_open()) return false;
                inj->close_modal(true);
                return true;
            };
            ui_ops.add_timeline_button = [](void* ud, const char* mod, const char* item, const char* title,
                                             ArkPauseTimelineQueryFn query, ArkPauseTimelineSeekFn seek, void* data) {
                return static_cast<NativeMenuModule*>(ud)->add_timeline_button(mod, item, title, query, seek, data);
            };
            ui_ops.remove_timeline_button = [](void* ud, const char* mod, uint64_t handle) {
                return static_cast<NativeMenuModule*>(ud)->remove_timeline_button(mod, handle);
            };
            rs->register_settings_ui_ops(ui_ops);
        }
        if (ctx.events) {
            subs_.subscribe<PostSceneEnterEvent>(*ctx.events, [this](const PostSceneEnterEvent& ev) {
                if (settings_ui_) settings_ui_->on_scene_enter(ev.scene.name, ev.scene.root);
            });
            subs_.subscribe<SceneExitPreEvent>(*ctx.events, [this](const SceneExitPreEvent& ev) {
                if (settings_ui_) settings_ui_->on_scene_exit(ev.scene.name, ev.scene.root);
            });
            subs_.subscribe<GameplayExitEvent>(*ctx.events, [this](const GameplayExitEvent& ev) {
                if (ev.exit && ev.exit->scene.active_game && native_menu_) {
                    close_timeline();
                    native_menu_->on_gameplay_exit();
                }
            });
            subs_.subscribe<SceneExitEvent>(*ctx.events, [this](const SceneExitEvent& ev) {
                if (ev.scene.name == "PauseLayer" && native_menu_) {
                    close_timeline();
                    native_menu_->on_pause_overlay_exit(ev.scene.scene);
                }
            });
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (timeline_owner_ == ev.mod_id) close_timeline();
                std::erase_if(timeline_buttons_, [&](const auto& entry) { return entry.second == ev.mod_id; });
                if (settings_ui_) settings_ui_->unregister_mod(ev.mod_id);
                if (native_menu_) native_menu_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (native_menu_ && ctx.bindings && ctx.bindings->verified_layout &&
            !ctx.safe_mode && ctx.inline_hooks_available && deps().hook_facet) {
            (void)native_menu_->install(*ctx.image, deps().hook_facet->hook_registry());
            if (native_menu_->status().native_settings_hooked && settings_ui_) {
                native_menu_->enable_native_settings_pages(true);
                settings_ui_->set_native_settings_button_enabled(false);
            }
        }
        return true;
    }

    void shutdown() override {
        if (auto* rs = deps().runtime_services_registry) {
            rs->register_settings_ui_ops({});
        }
        subs_.clear();
        close_timeline();
        if (native_menu_) native_menu_->uninstall();
    }

    std::vector<std::string> provided_capabilities() const override {
        if (!native_menu_) return {};
        std::vector<std::string> out;
        const auto st = native_menu_->status();
        if (st.native_settings_hooked) out.emplace_back("native_settings_pages");
        if (st.pause_overlay_hooked) out.emplace_back("pause_overlay_hooks");
        return out;
    }

private:
    static constexpr std::string_view kTimelineModal = "__ark.pause_timeline";

    uint64_t add_timeline_button(std::string mod, const char* item, std::string title,
                                 ArkPauseTimelineQueryFn query, ArkPauseTimelineSeekFn seek, void* data) {
        if (!native_menu_ || !deps().touch_router || mod.empty()) return 0;
        const auto handle = native_menu_->add_pause_button(mod, item, title,
            [this, mod, title, query, seek, data](const std::string&) {
                open_timeline(mod, title, query, seek, data);
            });
        if (handle) timeline_buttons_.emplace(handle, std::move(mod));
        return handle;
    }

    bool remove_timeline_button(std::string_view mod, uint64_t handle) {
        const auto it = timeline_buttons_.find(handle);
        if (it == timeline_buttons_.end() || it->second != mod) return false;
        timeline_buttons_.erase(it);
        if (timeline_owner_ == mod) close_timeline();
        return native_menu_->remove_pause_button(handle);
    }

    void open_timeline(std::string_view mod, std::string_view title,
                       ArkPauseTimelineQueryFn query, ArkPauseTimelineSeekFn seek, void* data) {
        int32_t position = 0;
        int32_t duration = 0;
        if (timeline_canvas_ || !query(&position, &duration, data) || duration <= 0) return;
        auto& ui = *deps().ui_bridge;
        auto& touch = *deps().touch_router;
        const auto root = native_menu_->pause_overlay_root();
        if (!root || !ui.is_valid(root)) return;
        timeline_canvas_ = ui.create_draw_node(mod, root, 220);
        if (!timeline_canvas_) return;
        timeline_owner_ = mod;
        const auto vr = ui.get_visible_rect();
        const float cx = vr.origin_x + vr.width * 0.5f;
        const float cy = vr.origin_y + vr.height * 0.5f;
        const float width = std::min(680.0f, vr.width * 0.88f);
        ui.draw_solid_rect(timeline_canvas_, vr.origin_x, vr.origin_y, vr.width, vr.height, {12, 10, 22, 168});
        ui.draw_solid_rect(timeline_canvas_, cx - width * 0.5f, cy - 95.0f, width, 190.0f, {33, 28, 49, 255});
        const auto label = [&](std::string_view text, float y) {
            const auto h = ui.create_label(mod, timeline_canvas_, text, 0.65f);
            if (h) ui.set_position(h, cx, y);
            return h;
        };
        label(title, cy + 64.0f);
        const auto position_label = label("", cy + 29.0f);
        const auto close_button = label("返回暂停", cy - 60.0f);
        const auto show_position = [&ui, position_label](int32_t ms) {
            char time[32]{};
            std::snprintf(time, sizeof(time), "%02d:%02d.%03d", ms / 60000, ms / 1000 % 60, ms % 1000);
            ui.set_text(position_label, time);
        };
        show_position(std::clamp(position, 0, duration));
        SliderSpec spec{};
        spec.x = cx;
        spec.y = cy - 4.0f;
        spec.width = width * 0.82f;
        spec.max_value = static_cast<float>(duration);
        spec.initial_value = static_cast<float>(std::clamp(position, 0, duration));
        spec.step = 1.0f;
        const auto slider = ui.create_slider(mod, timeline_canvas_, spec);
        if (!slider || !close_button) {
            close_timeline();
            return;
        }
        const auto scene = ui.owner_scene_of(root);
        timeline_drag_ = touch.bind_slider(std::string(mod), slider, {}, true,
            [&ui, query, seek, data, slider, show_position](float value, int phase) {
                int32_t ms = static_cast<int32_t>(std::lround(value));
                if (phase == 2 && seek(ms, data)) {
                    show_position(ms);
                } else if (phase >= 2) {
                    int32_t duration = 0;
                    if (query(&ms, &duration, data)) {
                        ui.set_slider_value(slider, static_cast<float>(ms));
                        show_position(ms);
                    }
                } else {
                    show_position(ms);
                }
            });
        timeline_close_ = touch.register_button(std::string(mod), scene, close_button, {}, true,
                                                 [this] { close_timeline(); });
        if (!timeline_drag_ || !timeline_close_) {
            close_timeline();
            return;
        }
        ModalOptions opts{};
        opts.owner_mod_id = mod;
        opts.owner_scene = scene;
        opts.allow_nodes = {slider, close_button};
        opts.on_back_key = [this] { close_timeline(); };
        touch.push_modal_ex(std::string(kTimelineModal), std::move(opts));
    }

    void close_timeline() {
        if (!timeline_canvas_) return;
        auto& touch = *deps().touch_router;
        if (timeline_drag_) touch.unregister_scroll_area(timeline_drag_);
        if (timeline_close_) touch.unregister_button(timeline_close_);
        touch.pop_modal(kTimelineModal);
        deps().ui_bridge->remove_node(timeline_canvas_);
        timeline_canvas_ = kInvalidNodeHandle;
        timeline_drag_ = timeline_close_ = 0;
        timeline_owner_.clear();
    }

    EventSubscriptionScope subs_;
    std::unique_ptr<NativeMenuService> native_menu_;
    std::unique_ptr<SettingsUiInjector> settings_ui_;
    std::unordered_map<uint64_t, std::string> timeline_buttons_;
    ArkNodeHandle timeline_canvas_ = kInvalidNodeHandle;
    uint64_t timeline_drag_ = 0;
    uint64_t timeline_close_ = 0;
    std::string timeline_owner_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_native_menu_module() {
    return std::make_unique<NativeMenuModule>();
}

} // namespace ark::runtime
