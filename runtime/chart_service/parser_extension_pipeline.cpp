#include "chart_service/parser_extension_internal.hpp"

#include <algorithm>
#include <unordered_set>

#include "chart_service/aff_document.hpp"

namespace ark::runtime {

using namespace parser_ext_detail;

ParserRecordProcessResult ParserExtensionService::run_builtin_parse(std::string_view target,
                                                                    std::string_view input,
                                                                    const ParserSourceContext& ctx,
                                                                    bool allow_extend_stages) {
    record_native_parse_call(target);
    ParserRecordProcessResult res;
    res.text.assign(input);

    std::vector<TokenizeEntry> tok_snap;
    std::vector<StatementEntry> stmt_snap;
    std::vector<UnknownEntry> unk_snap;
    std::vector<ParserGrammarSpec> gram_snap;
    if (allow_extend_stages) {
        std::lock_guard lock(mutex_);
        for (const auto& e : tokenizers_) if (matches_target(e.target, target)) tok_snap.push_back(e);
        for (const auto& e : statements_) if (matches_target(e.target, target)) stmt_snap.push_back(e);
        for (const auto& e : unknowns_)   if (matches_target(e.target, target)) unk_snap.push_back(e);
        for (const auto& g : grammars_)   if (g.target == target) gram_snap.push_back(g);
    }

    if (target == "song" || target == "pack" || target == "unlocks") {
        std::string parse_err;
        auto parsed = json::parse(input, &parse_err);
        if (!parsed || !parsed->is_obj()) {
            res.ok = false;
            res.error = "Invalid " + std::string(target) + " JSON: " + (parse_err.empty() ? "expected object" : parse_err);
            ParserDiagnosticItem diag{
                .code = "parse_error", .severity = "error", .stage = "parse",
                .target = std::string(target), .record_id = ctx.record_id, .path = "/",
                .owner_mod_id = ctx.owner_mod_id, .message = res.error, .pass_id = ctx.pass_id};
            res.diagnostics.push_back(diag);
            record_failure(std::move(diag));
            return res;
        }

        auto& obj = std::get<JsonObject>(parsed->v);
        std::string rec_id = ctx.record_id;
        if (const auto* id_v = find_obj_field(obj, "id"); id_v && id_v->is_str()) {
            rec_id = id_v->as_str();
        }
        JsonVal ir = make_empty_ir(target, rec_id, ctx, allow_extend_stages ? "extend" : "native");
        auto& ir_obj = std::get<JsonObject>(ir.v);
        auto& refs = std::get<JsonArray>(find_obj_field(ir_obj, "refs")->v);
        auto& unknown = std::get<JsonArray>(find_obj_field(ir_obj, "unknown")->v);

        if (target == "song") {
            if (const auto* set_v = find_obj_field(obj, "set"); set_v && set_v->is_str() && !set_v->as_str().empty()) {
                JsonObject ref;
                ref.emplace_back("kind", JsonVal{std::string("pack")});
                ref.emplace_back("id", JsonVal{set_v->as_str()});
                ref.emplace_back("field", JsonVal{std::string("set")});
                refs.emplace_back(std::move(ref));
            }
            if (const auto* diffs = find_obj_field(obj, "difficulties"); diffs && diffs->is_arr()) {
                upsert_obj_field(ir_obj, "children", *diffs);
            }
        } else if (target == "pack") {
            if (const auto* pp = find_obj_field(obj, "pack_parent"); pp && pp->is_str() && !pp->as_str().empty()) {
                JsonObject ref;
                ref.emplace_back("kind", JsonVal{std::string("pack")});
                ref.emplace_back("id", JsonVal{pp->as_str()});
                ref.emplace_back("field", JsonVal{std::string("pack_parent")});
                refs.emplace_back(std::move(ref));
            }
        }

        if (target == "song" || target == "pack") {
            const auto& known = (target == "song") ? known_song_keys() : known_pack_keys();
            std::vector<std::pair<std::string, JsonVal>> replacements;
            for (const auto& [k, v] : obj) {
                if (known.contains(k)) continue;
                std::string disposition = "keep";
                if (!unk_snap.empty()) {
                    JsonObject seg;
                    seg.emplace_back("kind", JsonVal{std::string("field")});
                    seg.emplace_back("path", JsonVal{"/" + k});
                    seg.emplace_back("key", JsonVal{k});
                    seg.emplace_back("raw", v);
                    const std::string seg_json = json::serialize(JsonVal{std::move(seg)});
                    for (const auto& u : unk_snap) {
                        std::string uerr;
                        const auto decision = u.fn(seg_json, ctx, &uerr);
                        if (!uerr.empty()) {
                            record_failure(ParserDiagnosticItem{
                                .code = "unknown_hook_error", .severity = "error", .stage = "unknown",
                                .target = std::string(target), .record_id = rec_id, .path = "/" + k,
                                .owner_mod_id = u.owner_mod_id, .message = uerr, .pass_id = ctx.pass_id});
                            continue;
                        }
                        if (decision.action == "reject") {
                            res.ok = false;
                            res.error = decision.reason.empty() ? ("Rejected unknown field '/" + k + "'") : decision.reason;
                            ParserDiagnosticItem diag{
                                .code = "unknown_rejected", .severity = "error", .stage = "unknown",
                                .target = std::string(target), .record_id = rec_id, .path = "/" + k,
                                .owner_mod_id = u.owner_mod_id, .message = res.error, .pass_id = ctx.pass_id};
                            res.diagnostics.push_back(diag);
                            record_failure(std::move(diag));
                            return res;
                        }
                        if (decision.action == "transform" && !decision.replacement_json.empty()) {
                            if (auto rep = json::parse(decision.replacement_json)) {
                                replacements.emplace_back(k, std::move(*rep));
                                disposition = "transformed";
                            }
                            break;
                        }
                        if (decision.action == "keep" || decision.action == "delegate") {
                            disposition = decision.action;
                            break;
                        }
                    }
                }
                JsonObject unk_rec;
                unk_rec.emplace_back("path", JsonVal{"/" + k});
                unk_rec.emplace_back("raw", v);
                unk_rec.emplace_back("disposition", JsonVal{disposition});
                unk_rec.emplace_back("consumed", JsonVal{false});
                unknown.emplace_back(std::move(unk_rec));
            }
            for (auto& [k, nv] : replacements) {
                upsert_obj_field(obj, k, std::move(nv));
                res.modified = true;
            }
        }

        upsert_obj_field(ir_obj, "fields", std::move(*parsed));
        res.ir_json = json::serialize(ir);
        res.text = derive_text_from_ir(target, res.ir_json);
        return res;
    }

    if (target == "aff") {
        std::string working(input);
        JsonVal custom_tokens{JsonArray{}};
        for (const auto& t : tok_snap) {
            std::string terr;
            if (auto out_toks = t.fn(working, ctx, &terr)) {
                if (auto tv = json::parse(*out_toks); tv && tv->is_arr()) {
                    custom_tokens = std::move(*tv);
                    break;
                }
            } else if (!terr.empty()) {
                record_failure(ParserDiagnosticItem{
                    .code = "tokenize_error", .severity = "error", .stage = "tokenize",
                    .target = "aff", .record_id = ctx.record_id, .owner_mod_id = t.owner_mod_id,
                    .message = terr, .pass_id = ctx.pass_id});
            }
        }

        std::vector<std::string> warnings;
        AffSourceMap smap;
        AffDocument doc = AffDocument::parse(working, &warnings, &smap);
        std::string rec_id = ctx.record_id;
        if (rec_id.empty() && ctx.difficulty >= 0) rec_id = "diff:" + std::to_string(ctx.difficulty);

        JsonVal ir = make_empty_ir("aff", rec_id, ctx, allow_extend_stages ? "extend" : "native");
        auto& ir_obj = std::get<JsonObject>(ir.v);
        JsonObject fields;
        fields.emplace_back("audio_offset", JsonVal{static_cast<double>(doc.audio_offset)});
        fields.emplace_back("timing_point_density_factor", JsonVal{static_cast<double>(doc.timing_point_density_factor)});
        JsonObject headers_obj;
        for (const auto& [hk, hv] : doc.extra_headers) {
            headers_obj.emplace_back(hk, JsonVal{hv});
        }
        fields.emplace_back("headers", JsonVal{std::move(headers_obj)});
        JsonArray tg_arr;
        for (const auto& tg : doc.timing_groups) {
            JsonObject tgo;
            tgo.emplace_back("id", JsonVal{static_cast<double>(tg.id)});
            tgo.emplace_back("attributes", JsonVal{tg.attributes});
            tg_arr.emplace_back(std::move(tgo));
        }
        fields.emplace_back("timing_groups", JsonVal{std::move(tg_arr)});
        if (custom_tokens.is_arr() && !custom_tokens.as_arr()->empty()) {
            fields.emplace_back("tokens", std::move(custom_tokens));
        }

        std::unordered_set<std::string> grammar_keywords;
        for (const auto& g : gram_snap) {
            for (const auto& kw : g.keywords) grammar_keywords.insert(kw);
        }

        JsonArray children;
        auto& unknown = std::get<JsonArray>(find_obj_field(ir_obj, "unknown")->v);
        for (size_t i = 0; i < doc.events.size(); ++i) {
            const auto& ev = doc.events[i];
            JsonObject node;
            node.emplace_back("index", JsonVal{static_cast<double>(i + 1)});
            node.emplace_back("group", JsonVal{static_cast<double>(ev.timing_group)});
            node.emplace_back("time", JsonVal{static_cast<double>(ev.time_ms)});
            node.emplace_back("source_line", JsonVal{static_cast<double>(ev.source_line)});
            if (i < smap.events.size() && smap.events[i].first > 0) {
                node.emplace_back("source_start", JsonVal{static_cast<double>(smap.events[i].first)});
                node.emplace_back("source_end", JsonVal{static_cast<double>(smap.events[i].last)});
            }
            switch (ev.type) {
                case AffEventType::Timing:
                    node.emplace_back("type", JsonVal{std::string("timing")});
                    node.emplace_back("bpm", JsonVal{static_cast<double>(ev.bpm)});
                    node.emplace_back("beats", JsonVal{static_cast<double>(ev.beats)});
                    break;
                case AffEventType::Tap:
                    node.emplace_back("type", JsonVal{std::string("tap")});
                    node.emplace_back("lane", JsonVal{static_cast<double>(ev.lane)});
                    break;
                case AffEventType::Hold:
                    node.emplace_back("type", JsonVal{std::string("hold")});
                    node.emplace_back("lane", JsonVal{static_cast<double>(ev.lane)});
                    node.emplace_back("end_time", JsonVal{static_cast<double>(ev.end_time_ms)});
                    break;
                case AffEventType::Arc:
                    node.emplace_back("type", JsonVal{std::string("arc")});
                    node.emplace_back("end_time", JsonVal{static_cast<double>(ev.end_time_ms)});
                    node.emplace_back("x1", JsonVal{static_cast<double>(ev.x1)});
                    node.emplace_back("x2", JsonVal{static_cast<double>(ev.x2)});
                    node.emplace_back("y1", JsonVal{static_cast<double>(ev.y1)});
                    node.emplace_back("y2", JsonVal{static_cast<double>(ev.y2)});
                    node.emplace_back("easing", JsonVal{ev.easing});
                    node.emplace_back("color", JsonVal{static_cast<double>(ev.color)});
                    node.emplace_back("fx", JsonVal{ev.fx});
                    node.emplace_back("arctype", JsonVal{ev.arctype});
                    node.emplace_back("is_skyline", JsonVal{ev.is_skyline});
                    if (!ev.arctaps.empty()) {
                        JsonArray ats;
                        for (int32_t at : ev.arctaps) ats.emplace_back(static_cast<double>(at));
                        node.emplace_back("arctaps", JsonVal{std::move(ats)});
                    }
                    break;
                case AffEventType::Camera:
                    node.emplace_back("type", JsonVal{std::string("camera")});
                    node.emplace_back("duration", JsonVal{static_cast<double>(ev.duration_ms)});
                    node.emplace_back("easing", JsonVal{ev.cam_easing});
                    break;
                case AffEventType::SceneControl:
                    node.emplace_back("type", JsonVal{std::string("scenecontrol")});
                    node.emplace_back("sc_type", JsonVal{ev.sc_type});
                    break;
                case AffEventType::Custom:
                    node.emplace_back("type", JsonVal{std::string("custom")});
                    node.emplace_back("keyword", JsonVal{ev.custom_keyword});
                    node.emplace_back("raw", JsonVal{ev.raw_line});
                    break;
            }

            if (ev.type == AffEventType::Custom) {
                const std::string node_json = json::serialize(JsonVal{node});
                bool handled_by_stmt = false;
                for (const auto& s : stmt_snap) {
                    std::string serr;
                    if (auto out_node = s.fn(node_json, ctx, &serr)) {
                        if (auto parsed_node = json::parse(*out_node); parsed_node && parsed_node->is_obj()) {
                            node = std::get<JsonObject>(parsed_node->v);
                            handled_by_stmt = true;
                            res.modified = true;
                            break;
                        }
                    } else if (!serr.empty()) {
                        record_failure(ParserDiagnosticItem{
                            .code = "statement_error", .severity = "error", .stage = "statement",
                            .target = "aff", .record_id = rec_id, .owner_mod_id = s.owner_mod_id,
                            .message = serr, .line = ev.source_line, .pass_id = ctx.pass_id});
                    }
                }
                if (!handled_by_stmt && !grammar_keywords.contains(ev.custom_keyword)) {
                    std::string disposition = "keep";
                    for (const auto& u : unk_snap) {
                        std::string uerr;
                        const auto dec = u.fn(node_json, ctx, &uerr);
                        if (!uerr.empty()) {
                            record_failure(ParserDiagnosticItem{
                                .code = "unknown_hook_error", .severity = "error", .stage = "unknown",
                                .target = "aff", .record_id = rec_id, .owner_mod_id = u.owner_mod_id,
                                .message = uerr, .line = ev.source_line, .pass_id = ctx.pass_id});
                            continue;
                        }
                        if (dec.action == "reject") {
                            res.ok = false;
                            res.error = dec.reason.empty()
                                            ? ("Rejected unknown AFF statement '" + ev.custom_keyword + "'")
                                            : dec.reason;
                            ParserDiagnosticItem diag{
                                .code = "unknown_rejected", .severity = "error", .stage = "unknown",
                                .target = "aff", .record_id = rec_id, .owner_mod_id = u.owner_mod_id,
                                .message = res.error, .line = ev.source_line,
                                .start_byte = i < smap.events.size() ? smap.events[i].first : 0,
                                .end_byte = i < smap.events.size() ? smap.events[i].last : 0,
                                .pass_id = ctx.pass_id};
                            res.diagnostics.push_back(diag);
                            record_failure(std::move(diag));
                            return res;
                        }
                        if (dec.action == "transform" && !dec.replacement_json.empty()) {
                            if (auto rep = json::parse(dec.replacement_json); rep && rep->is_obj()) {
                                node = std::get<JsonObject>(rep->v);
                                disposition = "transformed";
                                res.modified = true;
                            }
                            break;
                        }
                        disposition = dec.action;
                        break;
                    }
                    JsonObject unk;
                    unk.emplace_back("path", JsonVal{"/events/" + std::to_string(i + 1)});
                    unk.emplace_back("keyword", JsonVal{ev.custom_keyword});
                    unk.emplace_back("raw", JsonVal{ev.raw_line});
                    unk.emplace_back("disposition", JsonVal{disposition});
                    unk.emplace_back("consumed", JsonVal{handled_by_stmt});
                    unk.emplace_back("line", JsonVal{static_cast<double>(ev.source_line)});
                    unknown.emplace_back(std::move(unk));
                }
            }
            children.emplace_back(std::move(node));
        }

        JsonArray diags_arr;
        for (const auto& w : warnings) {
            JsonObject wd;
            wd.emplace_back("severity", JsonVal{std::string("warning")});
            wd.emplace_back("code", JsonVal{std::string("aff_warning")});
            wd.emplace_back("message", JsonVal{w});
            diags_arr.emplace_back(std::move(wd));
            res.diagnostics.push_back(ParserDiagnosticItem{
                .code = "aff_warning", .severity = "warning", .stage = "parse",
                .target = "aff", .record_id = rec_id, .message = w, .pass_id = ctx.pass_id});
        }
        upsert_obj_field(ir_obj, "fields", JsonVal{std::move(fields)});
        upsert_obj_field(ir_obj, "children", JsonVal{std::move(children)});
        upsert_obj_field(ir_obj, "diagnostics", JsonVal{std::move(diags_arr)});
        res.ir_json = json::serialize(ir);
        return res;
    }

    res.ok = false;
    res.error = "Unsupported parser target '" + std::string(target) + "'";
    return res;
}

bool ParserExtensionService::normalize_and_enrich_ir(std::string_view target,
                                                     const ParserSourceContext& ctx,
                                                     std::string& io_ir_json,
                                                     std::vector<ParserDiagnosticItem>& out_diags) {
    auto parsed_ir = json::parse(io_ir_json);
    if (!parsed_ir || !parsed_ir->is_obj()) return false;
    auto& ir_obj = std::get<JsonObject>(parsed_ir->v);
    auto* fields_val = find_obj_field(ir_obj, "fields");
    if (!fields_val || !fields_val->is_obj()) return false;
    auto& fields_obj = std::get<JsonObject>(fields_val->v);

    JsonObject* target_map = &fields_obj;
    if (target == "aff") {
        auto* hdrs = find_obj_field(fields_obj, "headers");
        if (hdrs && hdrs->is_obj()) target_map = &std::get<JsonObject>(hdrs->v);
    }

    std::vector<FieldEntry> field_snap;
    std::vector<FieldApplyEntry> apply_snap;
    {
        std::lock_guard lock(mutex_);
        for (const auto& f : fields_) {
            if (f.spec.target == target || (target == "aff" && f.spec.target == "aff_header")) {
                field_snap.push_back(f);
            }
        }
        apply_snap = field_appliers_;
    }

    bool changed = false;
    for (const auto& fe : field_snap) {
        const auto& spec = fe.spec;
        JsonVal* cur_val = find_obj_field(*target_map, spec.key);

        if (!cur_val && !spec.rename_from.empty()) {
            if (JsonVal* legacy = find_obj_field(*target_map, spec.rename_from)) {
                JsonVal moved = *legacy;
                erase_obj_field(*target_map, spec.rename_from);
                cur_val = upsert_obj_field(*target_map, spec.key, std::move(moved));
                changed = true;
            }
        }

        if (cur_val && fe.migrate_fn) {
            std::string merr;
            const std::string cur_json = json::serialize(*cur_val);
            const std::string rec_json = json::serialize(JsonVal{*target_map});
            if (auto migrated = fe.migrate_fn(cur_json, rec_json, ctx, &merr)) {
                if (auto mv = json::parse(*migrated)) {
                    *cur_val = std::move(*mv);
                    changed = true;
                }
            } else if (!merr.empty()) {
                ParserDiagnosticItem diag{
                    .code = "field_migrate_error", .severity = "warning", .stage = "field_migrate",
                    .target = std::string(target), .record_id = ctx.record_id, .path = "/" + spec.key,
                    .owner_mod_id = spec.owner_mod_id, .message = merr, .pass_id = ctx.pass_id};
                out_diags.push_back(diag);
                record_failure(std::move(diag));
            }
        }

        if (!cur_val && spec.apply_default && !spec.default_json.empty()) {
            if (auto def_val = json::parse(spec.default_json)) {
                cur_val = upsert_obj_field(*target_map, spec.key, std::move(*def_val));
                changed = true;
            }
        }

        if (!cur_val && spec.required) {
            ParserDiagnosticItem diag{
                .code = "required_field_missing", .severity = "error", .stage = "validate",
                .target = std::string(target), .record_id = ctx.record_id, .path = "/" + spec.key,
                .owner_mod_id = spec.owner_mod_id,
                .message = "Required registered field '" + spec.key + "' is missing",
                .pass_id = ctx.pass_id};
            out_diags.push_back(diag);
            record_failure(std::move(diag));
        } else if (cur_val) {
            std::string cerr;
            if (!check_field_constraints(*cur_val, spec, cerr)) {
                ParserDiagnosticItem diag{
                    .code = "field_constraint_violation", .severity = "warning", .stage = "validate",
                    .target = std::string(target), .record_id = ctx.record_id, .path = "/" + spec.key,
                    .owner_mod_id = spec.owner_mod_id, .message = cerr, .pass_id = ctx.pass_id};
                out_diags.push_back(diag);
                record_failure(std::move(diag));
                if (!spec.default_json.empty()) {
                    if (auto def_val = json::parse(spec.default_json)) {
                        *cur_val = std::move(*def_val);
                        changed = true;
                    }
                }
            }
        }
    }

    if (auto* unk_v = find_obj_field(ir_obj, "unknown"); unk_v && unk_v->is_arr()) {
        for (auto& item : std::get<JsonArray>(unk_v->v)) {
            if (!item.is_obj()) continue;
            auto& uobj = std::get<JsonObject>(item.v);
            std::string key;
            if (const auto* pv = find_obj_field(uobj, "path"); pv && pv->is_str()) {
                key = pv->as_str();
                if (!key.empty() && key.front() == '/') key.erase(0, 1);
            }
            if (key.empty()) continue;
            const bool has_consumer = std::any_of(apply_snap.begin(), apply_snap.end(),
                                                  [&](const FieldApplyEntry& a) {
                                                      return matches_target(a.target, target) &&
                                                             (a.field_key == "*" || a.field_key == key);
                                                  });
            if (has_consumer) {
                upsert_obj_field(uobj, "consumed", JsonVal{true});
                changed = true;
            }
        }
    }

    if (changed) {
        io_ir_json = json::serialize(*parsed_ir);
    }
    return true;
}

std::string ParserExtensionService::derive_text_from_ir(std::string_view target, std::string_view ir_json) const {
    auto parsed = json::parse(ir_json);
    if (!parsed || !parsed->is_obj()) return {};
    if (target == "song" || target == "pack" || target == "unlocks") {
        if (const auto* fields = parsed->find("fields"); fields && fields->is_obj()) {
            return json::serialize(*fields);
        }
    }
    return {};
}

std::vector<ParserDiagnosticItem> ParserExtensionService::validate_ir(std::string_view target,
                                                                      std::string_view ir_json,
                                                                      const ParserSourceContext& ctx) {
    std::vector<ParserDiagnosticItem> out;
    std::vector<ValidatorEntry> val_snap;
    {
        std::lock_guard lock(mutex_);
        for (const auto& v : validators_) {
            if (matches_target(v.target, target)) val_snap.push_back(v);
        }
    }
    for (const auto& v : val_snap) {
        std::string verr;
        auto items = v.fn(ir_json, ctx, &verr);
        if (!verr.empty()) {
            ParserDiagnosticItem diag{
                .code = "validator_error", .severity = "warning", .stage = "validate",
                .target = std::string(target), .record_id = ctx.record_id, .path = "/",
                .owner_mod_id = v.owner_mod_id, .message = verr, .pass_id = ctx.pass_id};
            out.push_back(diag);
            record_failure(std::move(diag));
            continue;
        }
        for (auto& item : items) {
            if (item.target.empty()) item.target = std::string(target);
            if (item.stage.empty()) item.stage = "validate";
            if (item.owner_mod_id.empty()) item.owner_mod_id = v.owner_mod_id;
            if (item.record_id.empty()) item.record_id = ctx.record_id;
            item.pass_id = ctx.pass_id;
            if (item.severity == "error") record_failure(item);
            out.push_back(std::move(item));
        }
    }
    return out;
}

ParserRecordProcessResult ParserExtensionService::call_original(
    uint64_t pass_id, std::optional<std::string_view> override_input) {
    ParserRecordProcessResult res;
    ActivePassFrame* frame = tls_active_pass_;
    while (frame && frame->pass_id != pass_id) frame = frame->prev;
    if (!frame) {
        res.ok = false;
        res.error = "call_original requires an active pass_id";
        return res;
    }
    if (frame->in_original_call) {
        res.ok = false;
        res.error = "Recursive call_original detected and blocked";
        record_failure(ParserDiagnosticItem{
            .code = "recursive_call_original", .severity = "error", .stage = "replace",
            .target = frame->target, .record_id = frame->ctx.record_id,
            .message = res.error, .pass_id = pass_id});
        return res;
    }
    frame->in_original_call = true;
    frame->invoked_original = true;
    const std::string_view input = override_input.value_or(frame->current_input);
    res = run_builtin_parse(frame->target, input, frame->ctx, /*allow_extend_stages=*/false);
    frame->in_original_call = false;
    return res;
}

ParserRecordProcessResult ParserExtensionService::call_next(
    uint64_t pass_id, std::optional<std::string_view> override_input) {
    ParserRecordProcessResult res;
    ActivePassFrame* frame = tls_active_pass_;
    while (frame && frame->pass_id != pass_id) frame = frame->prev;
    if (!frame) {
        res.ok = false;
        res.error = "call_next requires an active pass_id";
        return res;
    }
    const size_t caller_slot = frame->chain_index;
    if (!frame->called_next_slots.insert(caller_slot).second) {
        res.ok = false;
        res.error = "Duplicate call_next from the same handler is forbidden";
        record_failure(ParserDiagnosticItem{
            .code = "duplicate_call_next", .severity = "error", .stage = "replace",
            .target = frame->target, .record_id = frame->ctx.record_id,
            .message = res.error, .pass_id = pass_id});
        return res;
    }

    const std::string_view next_input = override_input.value_or(frame->current_input);
    const size_t next_idx = caller_slot + 1;
    if (next_idx >= frame->chain.size()) {
        if (frame->active_mode == ParserMode::Replace) {
            res.ok = false;
            res.error = "End of replace handler chain reached (use call_original to invoke native parser explicitly)";
            return res;
        }
        return run_builtin_parse(frame->target, next_input, frame->ctx,
                                 /*allow_extend_stages=*/frame->active_mode == ParserMode::Extend);
    }

    const size_t saved_idx = frame->chain_index;
    const std::string saved_input = frame->current_input;
    frame->chain_index = next_idx;
    frame->current_input.assign(next_input);
    const auto& next_handler = frame->chain[next_idx];
    auto hres = next_handler.fn(frame->current_input, frame->ctx);
    frame->chain_index = saved_idx;
    frame->current_input = saved_input;

    if (!hres.ok) {
        res.ok = false;
        res.error = hres.error.empty() ? "Delegated handler failed" : hres.error;
        return res;
    }
    if (hres.is_ir) {
        std::string ir_err;
        auto parsed = json::parse(hres.output, &ir_err);
        if (!parsed || !is_valid_unified_ir(*parsed, frame->target, ir_err)) {
            res.ok = false;
            res.error = "Invalid Unified IR from delegated handler: " + ir_err;
            return res;
        }
        res.ok = true;
        res.modified = true;
        res.replaced_native = (frame->active_mode == ParserMode::Replace && !frame->invoked_original);
        res.ir_json = std::move(hres.output);
        res.text = derive_text_from_ir(frame->target, res.ir_json);
        return res;
    }
    res.ok = true;
    res.modified = true;
    res.text = std::move(hres.output);
    return res;
}

ParserRecordProcessResult ParserExtensionService::process_source(std::string_view target,
                                                                 std::string_view input,
                                                                 const ParserSourceContext& in_ctx) {
    ParserRecordProcessResult res;
    res.text.assign(input);
    if (!is_supported_target(target)) {
        res.ok = false;
        res.error = "Unsupported parser target '" + std::string(target) + "'";
        return res;
    }

    ParserSourceContext ctx = in_ctx;
    ctx.target = std::string(target);
    std::vector<DecoderEntry> dec_snap;
    std::vector<BeforeParseEntry> before_snap;
    std::vector<AfterParseEntry> after_snap;
    std::vector<HandlerEntry> replace_chain;
    std::vector<HandlerEntry> extend_chain;
    std::vector<HandlerEntry> transform_chain;
    std::vector<HandlerEntry> observe_chain;
    bool has_extend_hooks = false;
    {
        std::lock_guard lock(mutex_);
        ctx.pass_id = next_pass_id_++;
        for (const auto& d : decoders_) {
            if (matches_target(d.spec.target, target) &&
                (ctx.format.empty() || d.spec.format == ctx.format)) {
                dec_snap.push_back(d);
            }
        }
        for (const auto& b : before_parse_) if (matches_target(b.target, target)) before_snap.push_back(b);
        for (const auto& a : after_parse_)  if (matches_target(a.target, target)) after_snap.push_back(a);
        const std::string effective_fmt =
            ctx.format.empty() ? std::string(target == "aff" ? "aff" : "json") : ctx.format;
        for (const auto& h : handlers_) {
            if (h.spec.target != target) continue;
            if (!h.spec.formats.empty() &&
                std::find(h.spec.formats.begin(), h.spec.formats.end(), effective_fmt) == h.spec.formats.end()) {
                continue;
            }
            switch (h.spec.mode) {
                case ParserMode::Replace:   replace_chain.push_back(h); break;
                case ParserMode::Extend:    extend_chain.push_back(h); break;
                case ParserMode::Transform: transform_chain.push_back(h); break;
                case ParserMode::Observe:   observe_chain.push_back(h); break;
            }
        }
        has_extend_hooks = !extend_chain.empty() ||
            std::any_of(tokenizers_.begin(), tokenizers_.end(), [&](const auto& e) { return matches_target(e.target, target); }) ||
            std::any_of(statements_.begin(), statements_.end(), [&](const auto& e) { return matches_target(e.target, target); }) ||
            std::any_of(unknowns_.begin(), unknowns_.end(), [&](const auto& e) { return matches_target(e.target, target); }) ||
            std::any_of(grammars_.begin(), grammars_.end(), [&](const auto& g) { return g.target == target; });
    }

    // Stage 1: Format decoders (runs before native lexing/parsing)
    std::string working(input);
    bool produced_ir_directly = false;
    std::string ir_json;
    for (const auto& d : dec_snap) {
        if (!ctx.format.empty() && d.spec.format != ctx.format) continue;
        auto dres = d.fn(working, ctx);
        if (!dres.ok) {
            res.ok = false;
            res.error = dres.error.empty() ? ("Decoder '" + d.spec.format + "' failed") : dres.error;
            ParserDiagnosticItem diag{
                .code = "decoder_error", .severity = "error", .stage = "decode",
                .target = std::string(target), .record_id = ctx.record_id,
                .owner_mod_id = d.spec.owner_mod_id, .message = res.error, .pass_id = ctx.pass_id};
            res.diagnostics.push_back(diag);
            record_failure(std::move(diag));
            return res;
        }
        if (dres.matched) {
            res.modified = true;
            if (dres.is_ir) {
                std::string ir_err;
                auto pv = json::parse(dres.output, &ir_err);
                if (!pv || !is_valid_unified_ir(*pv, target, ir_err)) {
                    res.ok = false;
                    res.error = "Decoder returned invalid Unified IR: " + ir_err;
                    ParserDiagnosticItem diag{
                        .code = "invalid_ir", .severity = "error", .stage = "decode",
                        .target = std::string(target), .record_id = ctx.record_id,
                        .owner_mod_id = d.spec.owner_mod_id, .message = res.error, .pass_id = ctx.pass_id};
                    res.diagnostics.push_back(diag);
                    record_failure(std::move(diag));
                    return res;
                }
                ir_json = std::move(dres.output);
                produced_ir_directly = true;
                res.replaced_native = true;
            } else {
                working = std::move(dres.output);
            }
            break;
        }
    }

    // Stage 2: on_before_parse
    if (!produced_ir_directly) {
        for (const auto& bp : before_snap) {
            std::string berr;
            auto next_text = bp.fn(working, ctx, &berr);
            if (!berr.empty()) {
                ParserDiagnosticItem diag{
                    .code = "before_parse_error", .severity = "warning", .stage = "before_parse",
                    .target = std::string(target), .record_id = ctx.record_id,
                    .owner_mod_id = bp.owner_mod_id, .message = berr, .pass_id = ctx.pass_id};
                res.diagnostics.push_back(diag);
                record_failure(std::move(diag));
                continue;
            }
            if (next_text && !next_text->empty() && *next_text != working) {
                working = std::move(*next_text);
                res.modified = true;
            }
        }
    }

    // Stage 3: Mode dispatch (Replace > Extend > Transform > Observe / Built-in)
    if (!produced_ir_directly) {
        if (!replace_chain.empty()) {
            ActivePassFrame frame;
            frame.pass_id = ctx.pass_id;
            frame.target = std::string(target);
            frame.ctx = ctx;
            frame.current_input = working;
            frame.active_mode = ParserMode::Replace;
            frame.chain = replace_chain;
            frame.chain_index = 0;
            frame.prev = tls_active_pass_;
            tls_active_pass_ = &frame;
            auto hres = replace_chain[0].fn(working, ctx);
            tls_active_pass_ = frame.prev;

            if (!hres.ok || !hres.handled) {
                res.ok = false;
                res.error = hres.error.empty() ? "Replace parser failed or returned no result" : hres.error;
                ParserDiagnosticItem diag{
                    .code = "replace_failed", .severity = "error", .stage = "replace",
                    .target = std::string(target), .record_id = ctx.record_id,
                    .owner_mod_id = replace_chain[0].spec.owner_mod_id,
                    .message = res.error, .pass_id = ctx.pass_id};
                res.diagnostics.push_back(diag);
                record_failure(std::move(diag));
                return res;
            }
            if (hres.is_ir) {
                std::string ir_err;
                auto pv = json::parse(hres.output, &ir_err);
                if (!pv || !is_valid_unified_ir(*pv, target, ir_err)) {
                    res.ok = false;
                    res.error = "Replace parser returned invalid Unified IR: " + ir_err;
                    ParserDiagnosticItem diag{
                        .code = "invalid_ir", .severity = "error", .stage = "replace",
                        .target = std::string(target), .record_id = ctx.record_id,
                        .owner_mod_id = replace_chain[0].spec.owner_mod_id,
                        .message = res.error, .pass_id = ctx.pass_id};
                    res.diagnostics.push_back(diag);
                    record_failure(std::move(diag));
                    return res;
                }
                ir_json = std::move(hres.output);
                res.modified = true;
                res.replaced_native = !frame.invoked_original;
                if (res.replaced_native) {
                    std::lock_guard lock(mutex_);
                    replace_bypass_calls_[std::string(target)] += 1;
                }
            } else {
                res.ok = false;
                res.error = "Replace parser must return Unified IR (use transform mode for text re-serialization)";
                ParserDiagnosticItem diag{
                    .code = "replace_requires_ir", .severity = "error", .stage = "replace",
                    .target = std::string(target), .record_id = ctx.record_id,
                    .owner_mod_id = replace_chain[0].spec.owner_mod_id,
                    .message = res.error, .pass_id = ctx.pass_id};
                res.diagnostics.push_back(diag);
                record_failure(std::move(diag));
                return res;
            }
        } else {
            if (!transform_chain.empty()) {
                ActivePassFrame frame;
                frame.pass_id = ctx.pass_id;
                frame.target = std::string(target);
                frame.ctx = ctx;
                frame.current_input = working;
                frame.active_mode = ParserMode::Transform;
                frame.chain = transform_chain;
                frame.prev = tls_active_pass_;
                tls_active_pass_ = &frame;
                for (size_t i = 0; i < transform_chain.size(); ++i) {
                    frame.chain_index = i;
                    frame.current_input = working;
                    auto hres = transform_chain[i].fn(working, ctx);
                    if (!hres.ok) {
                        ParserDiagnosticItem diag{
                            .code = "transform_error", .severity = "warning", .stage = "transform",
                            .target = std::string(target), .record_id = ctx.record_id,
                            .owner_mod_id = transform_chain[i].spec.owner_mod_id,
                            .message = hres.error.empty() ? "Transform handler failed" : hres.error,
                            .pass_id = ctx.pass_id};
                        res.diagnostics.push_back(diag);
                        record_failure(std::move(diag));
                        continue;
                    }
                    if (hres.handled && !hres.is_ir && !hres.output.empty()) {
                        working = std::move(hres.output);
                        res.modified = true;
                    }
                }
                tls_active_pass_ = frame.prev;
            }

            bool extend_produced_ir = false;
            if (!extend_chain.empty()) {
                ActivePassFrame frame;
                frame.pass_id = ctx.pass_id;
                frame.target = std::string(target);
                frame.ctx = ctx;
                frame.current_input = working;
                frame.active_mode = ParserMode::Extend;
                frame.chain = extend_chain;
                frame.chain_index = 0;
                frame.prev = tls_active_pass_;
                tls_active_pass_ = &frame;
                auto hres = extend_chain[0].fn(working, ctx);
                tls_active_pass_ = frame.prev;
                if (!hres.ok) {
                    res.ok = false;
                    res.error = hres.error.empty() ? "Extend handler failed" : hres.error;
                    ParserDiagnosticItem diag{
                        .code = "extend_failed", .severity = "error", .stage = "extend",
                        .target = std::string(target), .record_id = ctx.record_id,
                        .owner_mod_id = extend_chain[0].spec.owner_mod_id,
                        .message = res.error, .pass_id = ctx.pass_id};
                    res.diagnostics.push_back(diag);
                    record_failure(std::move(diag));
                    return res;
                }
                if (hres.handled && hres.is_ir) {
                    std::string ir_err;
                    auto pv = json::parse(hres.output, &ir_err);
                    if (pv && is_valid_unified_ir(*pv, target, ir_err)) {
                        ir_json = std::move(hres.output);
                        extend_produced_ir = true;
                        res.modified = true;
                    }
                } else if (hres.handled && !hres.output.empty()) {
                    working = std::move(hres.output);
                    res.modified = true;
                }
            }

            if (!extend_produced_ir) {
                auto built = run_builtin_parse(target, working, ctx, has_extend_hooks);
                if (!built.ok) {
                    res.ok = false;
                    res.error = built.error;
                    res.diagnostics.insert(res.diagnostics.end(), built.diagnostics.begin(), built.diagnostics.end());
                    return res;
                }
                if (built.modified) res.modified = true;
                ir_json = std::move(built.ir_json);
                res.diagnostics.insert(res.diagnostics.end(), built.diagnostics.begin(), built.diagnostics.end());
            }
        }
    } else if (res.replaced_native) {
        std::lock_guard lock(mutex_);
        replace_bypass_calls_[std::string(target)] += 1;
    }

    // Stage 4: Registered extension field migration, defaults & schema checks
    const std::string pre_enrich = ir_json;
    normalize_and_enrich_ir(target, ctx, ir_json, res.diagnostics);
    if (ir_json != pre_enrich) res.modified = true;

    // Stage 5: on_after_parse with controlled re-validation & rollback on invalid output
    for (const auto& ap : after_snap) {
        std::string aerr;
        auto next_ir = ap.fn(ir_json, ctx, &aerr);
        if (!aerr.empty()) {
            ParserDiagnosticItem diag{
                .code = "after_parse_error", .severity = "warning", .stage = "after_parse",
                .target = std::string(target), .record_id = ctx.record_id,
                .owner_mod_id = ap.owner_mod_id, .message = aerr, .pass_id = ctx.pass_id};
            res.diagnostics.push_back(diag);
            record_failure(std::move(diag));
            continue;
        }
        if (next_ir && !next_ir->empty() && *next_ir != ir_json) {
            std::string ir_err;
            auto pv = json::parse(*next_ir, &ir_err);
            if (!pv || !is_valid_unified_ir(*pv, target, ir_err)) {
                ParserDiagnosticItem diag{
                    .code = "after_parse_revalidation_failed", .severity = "warning", .stage = "after_parse",
                    .target = std::string(target), .record_id = ctx.record_id,
                    .owner_mod_id = ap.owner_mod_id,
                    .message = "Rolled back invalid after_parse mutation: " + ir_err,
                    .pass_id = ctx.pass_id};
                res.diagnostics.push_back(diag);
                record_failure(std::move(diag));
                continue;
            }
            ir_json = std::move(*next_ir);
            res.modified = true;
        }
    }

    // Stage 6: Composable validators
    auto val_diags = validate_ir(target, ir_json, ctx);
    for (auto& vd : val_diags) {
        if (vd.severity == "error") {
            res.ok = false;
            if (res.error.empty()) res.error = vd.message;
        }
        res.diagnostics.push_back(std::move(vd));
    }

    // Stage 7: Observe handlers (read-only)
    for (const auto& obs : observe_chain) {
        auto ores = obs.fn(ir_json, ctx);
        if (!ores.ok && !ores.error.empty()) {
            record_failure(ParserDiagnosticItem{
                .code = "observe_error", .severity = "warning", .stage = "observe",
                .target = std::string(target), .record_id = ctx.record_id,
                .owner_mod_id = obs.spec.owner_mod_id, .message = ores.error, .pass_id = ctx.pass_id});
        }
    }

    res.ir_json = std::move(ir_json);
    if (target == "song" || target == "pack" || target == "unlocks") {
        auto derived = derive_text_from_ir(target, res.ir_json);
        if (!derived.empty()) res.text = std::move(derived);
    } else {
        res.text = std::move(working);
    }
    return res;
}

} // namespace ark::runtime
