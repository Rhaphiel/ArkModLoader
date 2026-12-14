#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "chart_pipeline/chart_compilation_service.hpp"
#include "generated/chart_pipeline_deps.generated.hpp"

namespace ark::runtime {
namespace {

class ChartPipelineModule final : public ChartPipelineModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        chart_pipeline_ = std::make_unique<ChartCompilationService>(
            deps().sandbox_isolation, ctx.logger);
        chart_pipeline_->set_bindings(ctx.bindings);
        chart_pipeline_->set_note_pipeline(deps().note_pipeline);
        chart_pipeline_->set_parser_extensions(deps().parser_extension);
        if (deps().mod_bus_facet) {
            (void)chart_pipeline_->export_to_mod_bus(deps().mod_bus_facet->mod_bus());
        }
        ctx.publish->provide_service(chart_pipeline_.get());
        ctx.publish->provide_port<IChartPipelinePort>(chart_pipeline_.get());
        if (ctx.events) {
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (chart_pipeline_) chart_pipeline_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (chart_pipeline_) chart_pipeline_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!ctx.has_rtti() || !ctx.inline_hooks_available || !deps().hook_facet) return true;
        auto* bus = deps().mod_bus_facet ? &deps().mod_bus_facet->mod_bus() : nullptr;
        return chart_pipeline_->install(*ctx.image, deps().hook_facet->hook_registry(), bus);
    }

    void shutdown() override {
        subs_.clear();
        if (chart_pipeline_) chart_pipeline_->uninstall();
    }

    std::vector<std::string> provided_capabilities() const override {
        return (chart_pipeline_ && chart_pipeline_->is_installed())
            ? std::vector<std::string>{"chart_pipeline"}
            : std::vector<std::string>{};
    }

private:
    EventSubscriptionScope subs_;
    std::unique_ptr<ChartCompilationService> chart_pipeline_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_chart_pipeline_module() {
    return std::make_unique<ChartPipelineModule>();
}

} // namespace ark::runtime
