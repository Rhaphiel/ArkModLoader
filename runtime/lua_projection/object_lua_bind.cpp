#include "lua_projection/parser_lua_helpers.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "chart_service/aff_document.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/live_catalog_json.hpp"
#include "chart_service/live_catalog_service.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace ark::runtime {

using namespace parser_lua_detail;

namespace {

ParserExtensionService* get_object_service(lua_State* L) {
    auto* host = get_host(L);
    return host ? host->service<ParserExtensionService>() : nullptr;
}

std::string object_caller(lua_State* L) {
    const auto& id = caller_mod_id(L);
    return id.empty() ? std::string("unknown") : id;
}

void read_rc_map_from_json(const json::JsonVal& assets, const char* key, std::map<int32_t, std::string>& out) {
    const auto* m = assets.find(key);
    if (!m || !m->is_obj()) return;
    for (const auto& [k, v] : *m->as_obj()) {
        if (k.size() == 1 && k[0] >= '0' && k[0] <= '4' && v.is_str() && !v.as_str().empty()) {
            out[static_cast<int32_t>(k[0] - '0')] = v.as_str();
        }
    }
}

void populate_song_assets_from_json(const std::string& assets_json, LiveSongSpec& spec) {
    if (assets_json.empty()) return;
    auto parsed = json::parse(assets_json);
    if (!parsed || !parsed->is_obj()) return;
    auto read_s = [&](const char* k, std::string& dst) {
        if (const auto* v = parsed->find(k); v && v->is_str()) dst = v->as_str();
    };
    read_s("directory", spec.directory);
    read_s("aff_filename", spec.aff_filename);
    read_s("jacket_filename", spec.jacket_filename);
    read_s("small_jacket_filename", spec.small_jacket_filename);
    read_s("audio_filename", spec.audio_filename);
    read_s("preview_audio_filename", spec.preview_audio_filename);
    read_s("background_filename", spec.background_filename);
    read_s("revision", spec.revision);
    read_rc_map_from_json(*parsed, "aff_files", spec.aff_files);
    read_rc_map_from_json(*parsed, "jacket_files", spec.jacket_files);
    read_rc_map_from_json(*parsed, "small_jacket_files", spec.small_jacket_files);
    read_rc_map_from_json(*parsed, "audio_files", spec.audio_files);
    read_rc_map_from_json(*parsed, "background_files", spec.background_files);
    if (const auto* rc = parsed->find("rating_class"); rc && rc->is_int()) {
        spec.rating_class = static_cast<int32_t>(rc->as_int());
    }
    if (const auto* mask = parsed->find("declared_class_mask"); mask && mask->is_int()) {
        spec.declared_class_mask = static_cast<uint32_t>(mask->as_int());
    }
    if (const auto* kl = parsed->find("keep_local_scores"); kl && kl->is_bool()) {
        spec.keep_local_scores = kl->as_bool();
    }
}

void populate_song_update_assets_from_json(const std::string& assets_json, LiveSongUpdateSpec& upd) {
    if (assets_json.empty()) return;
    auto parsed = json::parse(assets_json);
    if (!parsed || !parsed->is_obj()) return;
    auto read_opt = [&](const char* k, std::optional<std::string>& dst) {
        if (const auto* v = parsed->find(k); v && v->is_str()) dst = v->as_str();
    };
    read_opt("directory", upd.directory);
    read_opt("aff_filename", upd.aff_filename);
    read_opt("jacket_filename", upd.jacket_filename);
    read_opt("small_jacket_filename", upd.small_jacket_filename);
    read_opt("audio_filename", upd.audio_filename);
    read_opt("preview_audio_filename", upd.preview_audio_filename);
    read_opt("background_filename", upd.background_filename);
    read_opt("revision", upd.revision);
    auto read_rc_opt = [&](const char* k, std::optional<std::map<int32_t, std::string>>& dst) {
        if (const auto* m = parsed->find(k); m && m->is_obj()) {
            std::map<int32_t, std::string> tmp;
            read_rc_map_from_json(*parsed, k, tmp);
            dst = std::move(tmp);
        }
    };
    read_rc_opt("aff_files", upd.aff_files);
    read_rc_opt("jacket_files", upd.jacket_files);
    read_rc_opt("small_jacket_files", upd.small_jacket_files);
    read_rc_opt("audio_files", upd.audio_files);
    read_rc_opt("background_files", upd.background_files);
    if (const auto* rc = parsed->find("rating_class"); rc && rc->is_int()) {
        upd.rating_class = static_cast<int32_t>(rc->as_int());
    }
    if (const auto* mask = parsed->find("declared_class_mask"); mask && mask->is_int()) {
        upd.declared_class_mask = static_cast<uint32_t>(mask->as_int());
    }
    if (const auto* kl = parsed->find("keep_local_scores"); kl && kl->is_bool()) {
        upd.keep_local_scores = kl->as_bool();
    }
}

void populate_pack_assets_from_json(const std::string& assets_json, LivePackSpec& spec) {
    if (assets_json.empty()) return;
    auto parsed = json::parse(assets_json);
    if (!parsed || !parsed->is_obj()) return;
    if (const auto* v = parsed->find("cover_path"); v && v->is_str()) spec.cover_path = v->as_str();
    if (const auto* v = parsed->find("custom_category"); v && v->is_str()) spec.custom_category = v->as_str();
    if (const auto* v = parsed->find("after_pack_id"); v && v->is_str()) spec.after_pack_id = v->as_str();
    if (const auto* v = parsed->find("before_pack_id"); v && v->is_str()) spec.before_pack_id = v->as_str();
}

void populate_pack_update_assets_from_json(const std::string& assets_json, LivePackUpdateSpec& upd) {
    if (assets_json.empty()) return;
    auto parsed = json::parse(assets_json);
    if (!parsed || !parsed->is_obj()) return;
    if (const auto* v = parsed->find("cover_path"); v && v->is_str()) upd.cover_path = v->as_str();
    if (const auto* v = parsed->find("custom_category"); v && v->is_str()) upd.custom_category = v->as_str();
    if (const auto* v = parsed->find("after_pack_id"); v && v->is_str()) upd.after_pack_id = v->as_str();
    if (const auto* v = parsed->find("before_pack_id"); v && v->is_str()) upd.before_pack_id = v->as_str();
}

ParserExtensionService::PublishBackendResult publish_object_backend(
    LuaScriptHost* host, const ManagedObjectInfo& obj, bool strict_refs, bool verify_media) {
    ParserExtensionService::PublishBackendResult res;
    if (!host) {
        res.error = "Script host unavailable";
        return res;
    }

    if (obj.kind == "song" || obj.kind == "pack") {
        auto* live = host->service<LiveCatalogService>();
        if (!live) {
            res.error = "LiveCatalogService unavailable";
            return res;
        }
        const auto rec_kind = (obj.kind == "song") ? CatalogRecordKind::Song : CatalogRecordKind::Pack;
        const bool exists = live->live_record_json(rec_kind, obj.id).has_value();

        CatalogTransactionRequest req;
        req.owner_mod_id = obj.owner_mod_id;
        req.strict_refs = strict_refs;
        req.verify_media = verify_media;
        req.skip_parser_hooks = true;

        CatalogChangeOp op;
        op.kind = rec_kind;
        op.id = obj.id;
        op.op = exists ? CatalogChangeOpKind::Update : CatalogChangeOpKind::Insert;
        if (obj.kind == "song") {
            std::string pack_id;
            if (auto pf = json::parse(obj.fields_json); pf && pf->is_obj()) {
                if (const auto* sv = pf->find("set"); sv && sv->is_str()) pack_id = sv->as_str();
            }
            if (!exists) {
                LiveSongSpec spec;
                spec.owner_mod_id = obj.owner_mod_id;
                spec.song_id = obj.id;
                spec.pack_id = pack_id;
                spec.song_json = obj.fields_json;
                populate_song_assets_from_json(obj.assets_json, spec);
                op.song_spec = std::move(spec);
            } else {
                LiveSongUpdateSpec upd;
                upd.owner_mod_id = obj.owner_mod_id;
                upd.song_id = obj.id;
                if (!pack_id.empty()) upd.pack_id = pack_id;
                upd.song_json = obj.fields_json;
                populate_song_update_assets_from_json(obj.assets_json, upd);
                op.song_update = std::move(upd);
            }
        } else {
            if (!exists) {
                LivePackSpec spec;
                spec.owner_mod_id = obj.owner_mod_id;
                spec.pack_id = obj.id;
                spec.pack_json = obj.fields_json;
                populate_pack_assets_from_json(obj.assets_json, spec);
                op.pack_spec = std::move(spec);
            } else {
                LivePackUpdateSpec upd;
                upd.owner_mod_id = obj.owner_mod_id;
                upd.pack_id = obj.id;
                upd.pack_json = obj.fields_json;
                populate_pack_update_assets_from_json(obj.assets_json, upd);
                op.pack_update = std::move(upd);
            }
        }
        req.ops.push_back(std::move(op));

        const auto tx = live->apply_changes(req);
        res.ok = tx.ok;
        res.rolled_back = tx.rolled_back;
        res.revision = tx.revision;
        res.error = tx.error;
        for (const auto& iss : tx.issues) {
            res.issues.push_back(ParserDiagnosticItem{
                .code = iss.code, .severity = iss.severity, .stage = "publish",
                .target = obj.kind, .record_id = iss.record_id.empty() ? obj.id : iss.record_id,
                .path = iss.field_path, .owner_mod_id = obj.owner_mod_id, .message = iss.message});
        }
        if (tx.ok) {
            if (auto norm = live->live_record_json(rec_kind, obj.id)) {
                res.normalized_fields_json = std::move(*norm);
            }
        }
        return res;
    }

    if (obj.kind == "unlock_rule") {
        auto* catalog = host->service<CatalogService>();
        if (!catalog) {
            res.error = "CatalogService unavailable";
            return res;
        }
        auto parsed = json::parse(obj.fields_json);
        if (!parsed || !parsed->is_obj()) {
            res.error = "unlock_rule fields must be a JSON object";
            return res;
        }
        CustomUnlockRule rule;
        rule.owner_mod_id = obj.owner_mod_id;
        rule.id = obj.id;
        auto rs = [&](const char* k, std::string& dst) {
            if (const auto* v = parsed->find(k); v && v->is_str()) dst = v->as_str();
        };
        auto ri = [&](const char* k, int32_t& dst) {
            if (const auto* v = parsed->find(k); v && v->is_int()) dst = static_cast<int32_t>(v->as_int());
        };
        rs("song_id", rule.song_id);
        rs("title", rule.title);
        rs("hint", rule.hint);
        rs("condition_type", rule.condition_type);
        rs("target_song_id", rule.target_song_id);
        ri("min_score", rule.min_score);
        ri("required_plays", rule.required_plays);
        ri("rating_class", rule.rating_class);
        ri("target_rating_class", rule.target_rating_class);
        std::string err;
        res.ok = catalog->register_unlock_rule(std::move(rule), &err);
        res.error = std::move(err);
        res.revision = catalog->catalog_revision();
        return res;
    }

    if (obj.kind == "aff") {
        res.ok = true;
        res.revision = 1;
        res.normalized_fields_json = obj.fields_json;
        return res;
    }

    res.error = "Unsupported publish kind '" + obj.kind + "'";
    return res;
}

} // namespace

int lua_object_create(lua_State* L) {
    auto* svc = get_object_service(L);
    const char* kind = luaL_checkstring(L, 1);
    if (!svc) { lua_pushnil(L); lua_pushliteral(L, "ParserExtensionService unavailable"); return 2; }

    std::string id;
    std::string fields_json;
    std::string ir_json;
    std::string assets_json;

    if (lua_istable(L, 2)) {
        id = lua_bind::string_field(L, 2, "id");
        lua_getfield(L, 2, "ir");
        const bool has_explicit_ir = lua_istable(L, -1);
        if (has_explicit_ir) {
            if (!lua_bind::encode_json(L, -1, ir_json)) {
                lua_pop(L, 1);
                lua_pushnil(L);
                lua_pushliteral(L, "IR table is not JSON-encodable");
                return 2;
            }
        }
        lua_pop(L, 1);

        lua_getfield(L, 2, "fields");
        const bool has_explicit_fields = lua_istable(L, -1);
        if (has_explicit_fields) {
            if (!lua_bind::encode_json(L, -1, fields_json)) {
                lua_pop(L, 1);
                lua_pushnil(L);
                lua_pushliteral(L, "Fields table is not JSON-encodable");
                return 2;
            }
        }
        lua_pop(L, 1);

        lua_getfield(L, 2, "assets");
        if (lua_istable(L, -1)) {
            if (!lua_bind::encode_json(L, -1, assets_json)) {
                lua_pop(L, 1);
                lua_pushnil(L);
                lua_pushliteral(L, "Assets table is not JSON-encodable");
                return 2;
            }
        }
        lua_pop(L, 1);

        // Allow passing Unified IR directly as arg 2 (has ir_version + fields)
        if (!has_explicit_ir && has_explicit_fields) {
            lua_getfield(L, 2, "ir_version");
            if (!lua_isnil(L, -1)) {
                lua_pop(L, 1);
                (void)lua_bind::encode_json(L, 2, ir_json);
            } else {
                lua_pop(L, 1);
            }
        }
    }

    std::string err;
    const uint64_t h = svc->create_object(object_caller(L), kind, id, fields_json, ir_json, assets_json, &err);
    if (h == 0) { lua_pushnil(L); lua_pushlstring(L, err.data(), err.size()); return 2; }
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_object_get_field(lua_State* L) {
    auto* svc = get_object_service(L);
    const uint64_t h = static_cast<uint64_t>(std::max<lua_Integer>(0, luaL_checkinteger(L, 1)));
    const auto path = parse_path_arg(L, 2);
    if (!svc) { lua_pushnil(L); lua_pushliteral(L, "ParserExtensionService unavailable"); return 2; }
    std::string val_json;
    std::string err;
    if (!svc->get_object_field(h, path, val_json, &err)) {
        lua_pushnil(L);
        if (!err.empty()) { lua_pushlstring(L, err.data(), err.size()); return 2; }
        return 1;
    }
    push_json_string(L, val_json, false);
    return 1;
}

int lua_object_set_field(lua_State* L) {
    auto* svc = get_object_service(L);
    const uint64_t h = static_cast<uint64_t>(std::max<lua_Integer>(0, luaL_checkinteger(L, 1)));
    const auto path = parse_path_arg(L, 2);
    luaL_checkany(L, 3);
    if (!svc) { lua_pushboolean(L, 0); lua_pushliteral(L, "ParserExtensionService unavailable"); return 2; }
    std::string val_json;
    if (!lua_bind::encode_json(L, 3, val_json)) {
        lua_pushboolean(L, 0);
        lua_pushliteral(L, "Field value is not JSON-encodable");
        return 2;
    }
    std::string err;
    return lua_bind::push_mutation_status(L, svc->set_object_field(object_caller(L), h, path, val_json, &err), err);
}

int lua_object_construct(lua_State* L) {
    auto* svc = get_object_service(L);
    const uint64_t h = static_cast<uint64_t>(std::max<lua_Integer>(0, luaL_checkinteger(L, 1)));
    if (!svc) { lua_pushboolean(L, 0); lua_pushliteral(L, "ParserExtensionService unavailable"); return 2; }
    std::string err;
    return lua_bind::push_mutation_status(L, svc->construct_object(object_caller(L), h, &err), err);
}

int lua_object_validate(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_object_service(L);
    const uint64_t h = static_cast<uint64_t>(std::max<lua_Integer>(0, luaL_checkinteger(L, 1)));
    if (!svc) {
        lua_createtable(L, 0, 3);
        lua_pushboolean(L, 0); lua_setfield(L, -2, "ok");
        set_string_field(L, "state", "released");
        lua_createtable(L, 0, 0); lua_setfield(L, -2, "issues");
        return 1;
    }

    auto backend = [host](const ManagedObjectInfo& info) -> std::vector<ParserDiagnosticItem> {
        std::vector<ParserDiagnosticItem> out;
        if (info.kind == "song" || info.kind == "pack") {
            std::vector<CatalogValidationIssue> issues;
            if (info.kind == "song") {
                std::string pid;
                if (auto pf = json::parse(info.fields_json); pf && pf->is_obj()) {
                    if (const auto* s = pf->find("set"); s && s->is_str()) pid = s->as_str();
                }
                (void)validate_and_normalize_live_song_json(info.fields_json, info.id, pid, -1, issues);
            } else {
                (void)validate_and_normalize_live_pack_json(info.fields_json, info.id, -1, issues);
            }
            for (const auto& iss : issues) {
                out.push_back(ParserDiagnosticItem{
                    .code = iss.code, .severity = iss.severity, .stage = "validate",
                    .target = info.kind, .record_id = info.id, .path = iss.field_path,
                    .owner_mod_id = info.owner_mod_id, .message = iss.message});
            }
        }
        (void)host;
        return out;
    };

    const auto res = svc->validate_object(h, backend);
    lua_createtable(L, 0, 3);
    lua_pushboolean(L, res.ok ? 1 : 0); lua_setfield(L, -2, "ok");
    set_string_field(L, "state", managed_object_state_name(res.state));
    push_diagnostics_array(L, res.issues); lua_setfield(L, -2, "issues");
    return 1;
}

int lua_object_publish(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_object_service(L);
    const uint64_t h = static_cast<uint64_t>(std::max<lua_Integer>(0, luaL_checkinteger(L, 1)));
    bool auto_construct = false;
    bool strict_refs = false;
    bool verify_media = false;
    if (lua_istable(L, 2)) {
        auto rb = [&](const char* k, bool& dst) {
            lua_getfield(L, 2, k);
            if (lua_isboolean(L, -1)) dst = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        };
        rb("auto_construct", auto_construct);
        rb("strict_refs", strict_refs);
        rb("verify_media", verify_media);
    }

    if (!svc) {
        lua_createtable(L, 0, 3);
        lua_pushboolean(L, 0); lua_setfield(L, -2, "ok");
        set_string_field(L, "error", "ParserExtensionService unavailable");
        lua_createtable(L, 0, 0); lua_setfield(L, -2, "issues");
        return 1;
    }

    const auto res = svc->publish_object(
        object_caller(L), h,
        [host, strict_refs, verify_media](const ManagedObjectInfo& obj, bool) {
            return publish_object_backend(host, obj, strict_refs, verify_media);
        },
        auto_construct);

    lua_createtable(L, 0, 10);
    lua_pushboolean(L, res.ok ? 1 : 0); lua_setfield(L, -2, "ok");
    lua_pushinteger(L, static_cast<lua_Integer>(res.handle)); lua_setfield(L, -2, "handle");
    set_string_field(L, "kind", res.kind);
    if (!res.id.empty()) set_string_field(L, "id", res.id);
    set_string_field(L, "state", managed_object_state_name(res.state));
    lua_pushinteger(L, static_cast<lua_Integer>(res.generation)); lua_setfield(L, -2, "generation");
    lua_pushinteger(L, static_cast<lua_Integer>(res.revision)); lua_setfield(L, -2, "revision");
    lua_pushboolean(L, res.rolled_back ? 1 : 0); lua_setfield(L, -2, "rolled_back");
    if (!res.error.empty()) set_string_field(L, "error", res.error);
    push_diagnostics_array(L, res.issues); lua_setfield(L, -2, "issues");
    return 1;
}

int lua_object_release(lua_State* L) {
    auto* svc = get_object_service(L);
    const uint64_t h = static_cast<uint64_t>(std::max<lua_Integer>(0, luaL_checkinteger(L, 1)));
    lua_pushboolean(L, (svc && svc->release_object(object_caller(L), h)) ? 1 : 0);
    return 1;
}

int lua_object_inspect(lua_State* L) {
    auto* svc = get_object_service(L);
    const uint64_t h = static_cast<uint64_t>(std::max<lua_Integer>(0, luaL_checkinteger(L, 1)));
    if (!svc) {
        ManagedObjectInfo invalid;
        invalid.handle = h;
        push_managed_object_info(L, invalid);
        return 1;
    }
    push_managed_object_info(L, svc->inspect_object(h));
    return 1;
}

#include "generated/idl_object_lua_bind.generated.hpp"

namespace lua_bind {

void register_object(ILuaBindingRegistrar& reg) {
    idl_register_object(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
