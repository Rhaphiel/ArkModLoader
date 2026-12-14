#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "chart_service/catalog_service.hpp"
#include "chart_service/custom_chart_service.hpp"
#include "chart_service/parser_extension_service.hpp"
#include "generated/catalog_deps.generated.hpp"

namespace ark::runtime {
namespace {

void copy_cstr_out(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

class CatalogModule final : public CatalogModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        vfs_hooks_ = deps().vfs;
        charts_materialized_.store(false, std::memory_order_release);
        if (deps().vfs_facet) {
            chart_service_ = std::make_unique<CustomChartService>(
                deps().vfs_facet->vfs(), ctx.cache_dir, ctx.logger);
        }
        catalog_service_ = std::make_unique<CatalogService>(
            chart_service_.get(), deps().mod_storage, ctx.logger);
        parser_ext_ = std::make_unique<ParserExtensionService>(ctx.logger);
        if (vfs_hooks_) {
            catalog_service_->set_asset_reader([this](std::string_view vpath) -> std::optional<std::string> {
                return vfs_hooks_ ? vfs_hooks_->read_effective_string(vpath) : std::nullopt;
            });
            catalog_service_->set_original_asset_reader([this](std::string_view vpath) -> std::optional<std::string> {
                return vfs_hooks_ ? vfs_hooks_->read_original_string(nullptr, vpath) : std::nullopt;
            });
        }
        ctx.publish->provide_service(chart_service_.get());
        ctx.publish->provide_port<ICustomChartPort>(chart_service_.get());
        ctx.publish->provide_service(catalog_service_.get());
        ctx.publish->provide_port<ICatalogPort>(catalog_service_.get());
        ctx.publish->provide_service(parser_ext_.get());
        ctx.publish->provide_port<IParserExtensionPort>(parser_ext_.get());
        if (ctx.events) {
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                charts_materialized_.store(false, std::memory_order_release);
                if (catalog_service_) catalog_service_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (parser_ext_) parser_ext_->unregister_mod(ev.mod_id);
                if (catalog_service_) catalog_service_->unregister_mod(ev.mod_id);
                if (chart_service_) chart_service_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (ctx.has_rtti() && !ctx.safe_mode && vfs_hooks_) {
            vfs_hooks_->set_pre_resolve_callback([this](const void* fu_self, std::string_view canon) {
                if (!chart_service_ || !vfs_hooks_ || !effective_sandbox_mode_) return;
                if (chart_service_->chart_count() == 0) return;
                if (canon != "songs/songlist" && canon != "songs/packlist") return;
                if (charts_materialized_.exchange(true, std::memory_order_acq_rel)) return;

                auto orig_songs = vfs_hooks_->read_original_string(fu_self, "songs/songlist");
                auto orig_packs = vfs_hooks_->read_original_string(fu_self, "songs/packlist");
                if (orig_songs && !orig_songs->empty()) {
                    chart_service_->materialize_and_mount(
                        effective_sandbox_mode_(),
                        *orig_songs,
                        orig_packs ? std::string_view(*orig_packs) : std::string_view{});
                }
            });
        }
        return true;
    }

    void on_runtime_ready(RuntimeContext& ctx) override {
        effective_sandbox_mode_ = ctx.effective_sandbox_mode;
        if (auto* rs = deps().runtime_services_registry) {
            RuntimeServicesCatalogOps ops{};
            ops.ctx = catalog_service_.get();
            ops.get_local_custom_song = [](void* ud, const char* song_id, ArkLocalCustomSongInfo* out_info) -> bool {
                auto* catalog = static_cast<CatalogService*>(ud);
                if (!catalog || !song_id || !out_info) return false;
                *out_info = {};
                const auto song = catalog->get_local_custom_song(song_id);
                if (!song) return false;
                out_info->found = 1;
                copy_cstr_out(out_info->pack_id, sizeof(out_info->pack_id), song->pack_id);
                uint32_t mask = 0;
                for (const auto& d : song->difficulties) {
                    if (d.rating_class >= 0 && d.rating_class < 32) {
                        mask |= (1u << static_cast<uint32_t>(d.rating_class));
                    }
                }
                out_info->difficulty_mask = mask;
                return true;
            };
            ops.reload = [](void* ud) -> bool {
                auto* catalog = static_cast<CatalogService*>(ud);
                return catalog && catalog->reload();
            };
            rs->register_catalog_ops(ops);
        }
    }

    void on_gl_ready(RuntimeContext&) override {
        auto* isolator = deps().sandbox_isolation;
        if (isolator && catalog_service_) {
            if (auto orig_ids = catalog_service_->list_original_song_ids()) {
                isolator->set_official_song_ids(std::move(*orig_ids));
            }
            (void)isolator->flush_pending_score_purges();
        }
    }

    void shutdown() override {
        subs_.clear();
        vfs_hooks_ = nullptr;
    }

private:
    EventSubscriptionScope subs_;
    IVfsPort* vfs_hooks_ = nullptr;
    std::atomic<bool> charts_materialized_{false};
    std::function<ArkSandboxMode()> effective_sandbox_mode_;
    std::unique_ptr<CustomChartService> chart_service_;
    std::unique_ptr<CatalogService> catalog_service_;
    std::unique_ptr<ParserExtensionService> parser_ext_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_catalog_module() {
    return std::make_unique<CatalogModule>();
}

} // namespace ark::runtime
