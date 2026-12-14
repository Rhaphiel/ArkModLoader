#include "chart_service/parser_extension_internal.hpp"

#include <cmath>

namespace ark::runtime {

using namespace parser_ext_detail;

std::optional<std::string> ParserExtensionService::resolve_registered_field_value(
    std::string_view target,
    std::string_view field_key,
    std::string_view record_json) const {
    if (!record_json.empty()) {
        if (auto parsed = json::parse(record_json); parsed && parsed->is_obj()) {
            if (field_key == "*") return std::string(record_json);
            if (const auto* fv = parsed->find(field_key)) {
                return json::serialize(*fv);
            }
            std::lock_guard lock(mutex_);
            for (const auto& f : fields_) {
                if (f.spec.target == target && f.spec.key == field_key) {
                    if (!f.spec.rename_from.empty()) {
                        if (const auto* lv = parsed->find(f.spec.rename_from)) {
                            return json::serialize(*lv);
                        }
                    }
                    if (!f.spec.default_json.empty()) return f.spec.default_json;
                }
            }
            return std::nullopt;
        }
    }
    std::lock_guard lock(mutex_);
    for (const auto& f : fields_) {
        if (f.spec.target == target && f.spec.key == field_key && !f.spec.default_json.empty()) {
            return f.spec.default_json;
        }
    }
    return std::nullopt;
}

void ParserExtensionService::apply_song_select_display(std::string_view song_id,
                                                       int32_t difficulty,
                                                       std::string_view record_json,
                                                       FieldApplyDisplayState& io_state) {
    if (!any_field_appliers_.load(std::memory_order_acquire)) return;
    std::vector<FieldApplyEntry> snap;
    uint64_t handle = 0;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : field_appliers_) {
            if (matches_target(e.target, "song") &&
                (e.consumer_stage == "*" || e.consumer_stage == "song_select_display")) {
                snap.push_back(e);
            }
        }
        if (auto it = active_published_handles_.find({"song", std::string(song_id)});
            it != active_published_handles_.end()) {
            handle = it->second;
        }
    }
    if (snap.empty()) return;

    for (const auto& e : snap) {
        auto val = resolve_registered_field_value("song", e.field_key, record_json);
        if (!val) continue;

        JsonObject ctx;
        ctx.emplace_back("target", JsonVal{std::string("song")});
        ctx.emplace_back("key", JsonVal{e.field_key});
        ctx.emplace_back("stage", JsonVal{std::string("song_select_display")});
        ctx.emplace_back("song_id", JsonVal{std::string(song_id)});
        ctx.emplace_back("difficulty", JsonVal{static_cast<double>(difficulty)});
        if (handle != 0) ctx.emplace_back("handle", JsonVal{static_cast<double>(handle)});
        JsonObject disp;
        disp.emplace_back("title", JsonVal{io_state.title});
        disp.emplace_back("artist", JsonVal{io_state.artist});
        disp.emplace_back("jacket", JsonVal{io_state.jacket});
        disp.emplace_back("unlocked", JsonVal{io_state.unlocked});
        disp.emplace_back("lock_hint", JsonVal{io_state.lock_hint});
        ctx.emplace_back("display", JsonVal{std::move(disp)});

        auto out = e.fn(*val, json::serialize(JsonVal{std::move(ctx)}));
        if (!out.ok) {
            record_failure(ParserDiagnosticItem{
                .code = "field_apply_error", .severity = "warning", .stage = "field_apply",
                .target = "song", .record_id = std::string(song_id), .path = "/" + e.field_key,
                .owner_mod_id = e.owner_mod_id,
                .message = out.error.empty() ? "song_select_display field consumer failed" : out.error});
            continue;
        }
        if (out.result_json.empty()) continue;
        if (auto res = json::parse(out.result_json); res && res->is_obj()) {
            if (const auto* t = res->find("title"); t && t->is_str()) { io_state.title = t->as_str(); io_state.changed = true; }
            if (const auto* a = res->find("artist"); a && a->is_str()) { io_state.artist = a->as_str(); io_state.changed = true; }
            if (const auto* j = res->find("jacket"); j && j->is_str()) { io_state.jacket = j->as_str(); io_state.changed = true; }
            if (const auto* u = res->find("unlocked"); u && u->is_bool()) { io_state.unlocked = u->as_bool(); io_state.changed = true; }
            if (const auto* h = res->find("lock_hint"); h && h->is_str()) { io_state.lock_hint = h->as_str(); io_state.changed = true; }
        }
    }
}

void ParserExtensionService::apply_before_launch(std::string_view song_id,
                                                 int32_t difficulty,
                                                 int32_t game_mode,
                                                 std::string_view record_json,
                                                 FieldApplyLaunchState& io_state) {
    if (!any_field_appliers_.load(std::memory_order_acquire)) return;
    std::vector<FieldApplyEntry> snap;
    uint64_t handle = 0;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : field_appliers_) {
            if (matches_target(e.target, "song") &&
                (e.consumer_stage == "*" || e.consumer_stage == "before_launch")) {
                snap.push_back(e);
            }
        }
        if (auto it = active_published_handles_.find({"song", std::string(song_id)});
            it != active_published_handles_.end()) {
            handle = it->second;
        }
    }
    if (snap.empty()) return;

    for (const auto& e : snap) {
        auto val = resolve_registered_field_value("song", e.field_key, record_json);
        if (!val) continue;

        JsonObject ctx;
        ctx.emplace_back("target", JsonVal{std::string("song")});
        ctx.emplace_back("key", JsonVal{e.field_key});
        ctx.emplace_back("stage", JsonVal{std::string("before_launch")});
        ctx.emplace_back("song_id", JsonVal{std::string(song_id)});
        ctx.emplace_back("difficulty", JsonVal{static_cast<double>(difficulty)});
        ctx.emplace_back("game_mode", JsonVal{static_cast<double>(game_mode)});
        if (handle != 0) ctx.emplace_back("handle", JsonVal{static_cast<double>(handle)});
        if (io_state.scroll_speed) ctx.emplace_back("scroll_speed", JsonVal{static_cast<double>(*io_state.scroll_speed)});

        auto out = e.fn(*val, json::serialize(JsonVal{std::move(ctx)}));
        if (!out.ok) {
            record_failure(ParserDiagnosticItem{
                .code = "field_apply_error", .severity = "warning", .stage = "field_apply",
                .target = "song", .record_id = std::string(song_id), .path = "/" + e.field_key,
                .owner_mod_id = e.owner_mod_id,
                .message = out.error.empty() ? "before_launch field consumer failed" : out.error});
            continue;
        }
        if (out.result_json.empty()) continue;
        if (auto res = json::parse(out.result_json); res && res->is_obj()) {
            if (const auto* al = res->find("allow"); al && al->is_bool() && !al->as_bool()) {
                io_state.allow = false;
                if (const auto* r = res->find("reason"); r && r->is_str()) io_state.deny_reason = r->as_str();
                io_state.changed = true;
                return;
            }
            if (const auto* sp = res->find("scroll_speed"); sp && sp->is_num() &&
                std::isfinite(sp->as_num()) && sp->as_num() > 0.0) {
                io_state.scroll_speed = static_cast<float>(sp->as_num());
                io_state.changed = true;
            }
            if (const auto* t = res->find("title"); t && t->is_str()) { io_state.title = t->as_str(); io_state.changed = true; }
            if (const auto* a = res->find("artist"); a && a->is_str()) { io_state.artist = a->as_str(); io_state.changed = true; }
            if (const auto* j = res->find("jacket_path"); j && j->is_str()) { io_state.jacket_path = j->as_str(); io_state.changed = true; }
            if (const auto* af = res->find("aff_override"); af && af->is_str()) { io_state.aff_override = af->as_str(); io_state.changed = true; }
        }
    }
}

void ParserExtensionService::apply_song_cell_update(std::string_view song_id,
                                                    int32_t rating_class,
                                                    std::string_view record_json,
                                                    void* /*cell_ptr*/) {
    if (!any_field_appliers_.load(std::memory_order_acquire)) return;
    std::vector<FieldApplyEntry> snap;
    uint64_t handle = 0;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : field_appliers_) {
            if (matches_target(e.target, "song") &&
                (e.consumer_stage == "*" || e.consumer_stage == "song_cell_update")) {
                snap.push_back(e);
            }
        }
        if (auto it = active_published_handles_.find({"song", std::string(song_id)});
            it != active_published_handles_.end()) {
            handle = it->second;
        }
    }
    if (snap.empty()) return;

    for (const auto& e : snap) {
        auto val = resolve_registered_field_value("song", e.field_key, record_json);
        if (!val) continue;
        JsonObject ctx;
        ctx.emplace_back("target", JsonVal{std::string("song")});
        ctx.emplace_back("key", JsonVal{e.field_key});
        ctx.emplace_back("stage", JsonVal{std::string("song_cell_update")});
        ctx.emplace_back("song_id", JsonVal{std::string(song_id)});
        ctx.emplace_back("rating_class", JsonVal{static_cast<double>(rating_class)});
        if (handle != 0) ctx.emplace_back("handle", JsonVal{static_cast<double>(handle)});
        auto out = e.fn(*val, json::serialize(JsonVal{std::move(ctx)}));
        if (!out.ok) {
            record_failure(ParserDiagnosticItem{
                .code = "field_apply_error", .severity = "warning", .stage = "field_apply",
                .target = "song", .record_id = std::string(song_id), .path = "/" + e.field_key,
                .owner_mod_id = e.owner_mod_id,
                .message = out.error.empty() ? "song_cell_update field consumer failed" : out.error});
        }
    }
}

void ParserExtensionService::apply_chart_build(std::string_view song_id,
                                               int32_t difficulty,
                                               std::string_view record_json,
                                               std::string_view aff_headers_json,
                                               FieldApplyChartState& io_state) {
    if (!any_field_appliers_.load(std::memory_order_acquire)) return;
    std::vector<FieldApplyEntry> snap;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : field_appliers_) {
            if ((matches_target(e.target, "song") || matches_target(e.target, "aff") || e.target == "aff_header") &&
                (e.consumer_stage == "*" || e.consumer_stage == "chart_build")) {
                snap.push_back(e);
            }
        }
    }
    if (snap.empty()) return;

    for (const auto& e : snap) {
        const std::string_view src_json = (e.target == "aff" || e.target == "aff_header") ? aff_headers_json : record_json;
        auto val = resolve_registered_field_value(e.target, e.field_key, src_json);
        if (!val) continue;
        JsonObject ctx;
        ctx.emplace_back("target", JsonVal{e.target});
        ctx.emplace_back("key", JsonVal{e.field_key});
        ctx.emplace_back("stage", JsonVal{std::string("chart_build")});
        ctx.emplace_back("song_id", JsonVal{std::string(song_id)});
        ctx.emplace_back("difficulty", JsonVal{static_cast<double>(difficulty)});
        auto out = e.fn(*val, json::serialize(JsonVal{std::move(ctx)}));
        if (!out.ok) {
            record_failure(ParserDiagnosticItem{
                .code = "field_apply_error", .severity = "warning", .stage = "field_apply",
                .target = e.target, .record_id = std::string(song_id), .path = "/" + e.field_key,
                .owner_mod_id = e.owner_mod_id,
                .message = out.error.empty() ? "chart_build field consumer failed" : out.error});
            continue;
        }
        if (out.result_json.empty()) continue;
        if (auto res = json::parse(out.result_json); res && res->is_obj()) {
            if (const auto* ns = res->find("not_saved"); ns && ns->is_bool() && ns->as_bool()) {
                io_state.mark_not_saved = true; io_state.changed = true;
            }
            if (const auto* er = res->find("enable_extended_arc_rules"); er && er->is_bool() && er->as_bool()) {
                io_state.enable_extended_arc_rules = true; io_state.changed = true;
            }
            if (const auto* lh = res->find("lower_hidden"); lh && lh->is_bool() && lh->as_bool()) {
                io_state.enable_lower_hidden = true; io_state.changed = true;
            }
        }
    }
}

} // namespace ark::runtime
