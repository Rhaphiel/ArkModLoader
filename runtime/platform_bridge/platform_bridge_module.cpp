#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "generated/platform_bridge_deps.generated.hpp"
#include "platform_bridge/platform_bridge_service.hpp"

namespace ark::runtime {
namespace {

class PlatformBridgeModule final : public PlatformBridgeModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        platform_bridge_ = std::make_unique<PlatformBridgeService>(
            ctx.base_files_dir + "/ark_asset_store", ctx.staging_root, ctx.logger, ctx.main_thread, ctx.base_files_dir);
        if (deps().mod_bus_facet) {
            (void)platform_bridge_->export_to_mod_bus(deps().mod_bus_facet->mod_bus());
        }
        if (const auto* binder = ctx.platform_adapters.get<PlatformBridgeBinder>(kPlatformBridgeBinderKey);
            binder && *binder) {
            (*binder)(*platform_bridge_, ctx.staging_root, ctx.logger);
        }
        ctx.publish->provide_service(platform_bridge_.get());
        ctx.publish->provide_port<IPlatformInputPort>(platform_bridge_.get());
        if (ctx.events) {
            subs_.subscribe_raw<FrameTickEvent>(
                *ctx.events,
                [](void* raw, const FrameTickEvent& ev) {
                    if (auto* pb = static_cast<PlatformBridgeService*>(raw)) {
                        pb->tick_store_watches(ev.dt);
                    }
                },
                platform_bridge_.get());
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (platform_bridge_) platform_bridge_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    void shutdown() override {
        subs_.clear();
        if (platform_bridge_) platform_bridge_->shutdown();
    }

    std::vector<std::string> provided_capabilities() const override {
        if (!platform_bridge_) return {};
        std::vector<std::string> out{"platform_bridge", "revisioned_asset_store"};
        if (platform_bridge_->status().jni_bridge_available) {
            out.emplace_back("platform_jni_bridge");
        }
        return out;
    }

private:
    EventSubscriptionScope subs_;
    std::unique_ptr<PlatformBridgeService> platform_bridge_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_platform_bridge_module() {
    return std::make_unique<PlatformBridgeModule>();
}

} // namespace ark::runtime
