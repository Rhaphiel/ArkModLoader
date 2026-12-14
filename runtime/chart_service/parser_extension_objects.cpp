#include "chart_service/parser_extension_internal.hpp"

#include <algorithm>

namespace ark::runtime {

using namespace parser_ext_detail;

uint64_t ParserExtensionService::create_object(std::string_view owner_mod_id,
                                               std::string_view kind,
                                               std::string_view id,
                                               std::string_view initial_fields_json,
                                               std::string_view initial_ir_json,
                                               std::string_view assets_json,
                                               std::string* out_error) {
    if (owner_mod_id.empty()) {
        if (out_error) *out_error = "owner_mod_id is required";
        return 0;
    }
    if (kind != "song" && kind != "pack" && kind != "aff" && kind != "unlock_rule") {
        if (out_error) *out_error = "Unsupported object kind '" + std::string(kind) + "'";
        return 0;
    }

    std::string fields_json = "{}";
    std::string ir_json;
    std::string resolved_id(id);

    if (!initial_ir_json.empty()) {
        std::string ierr;
        auto parsed = json::parse(initial_ir_json, &ierr);
        if (!parsed || !parsed->is_obj()) {
            if (out_error) *out_error = "Invalid initial IR JSON: " + ierr;
            return 0;
        }
        if (resolved_id.empty()) {
            if (const auto* id_v = parsed->find("id"); id_v && id_v->is_str()) resolved_id = id_v->as_str();
        }
        if (const auto* f = parsed->find("fields"); f && f->is_obj()) {
            fields_json = json::serialize(*f);
        }
        ir_json.assign(initial_ir_json);
    }
    if (!initial_fields_json.empty()) {
        std::string ferr;
        auto parsed = json::parse(initial_fields_json, &ferr);
        if (!parsed || !parsed->is_obj()) {
            if (out_error) *out_error = "Invalid initial fields JSON: " + ferr;
            return 0;
        }
        if (resolved_id.empty()) {
            if (const auto* id_v = parsed->find("id"); id_v && id_v->is_str()) resolved_id = id_v->as_str();
        }
        fields_json = json::serialize(*parsed);
    }

    std::lock_guard lock(mutex_);
    const uint64_t handle = next_object_handle_++;
    ManagedObjectInfo info;
    info.valid = true;
    info.handle = handle;
    info.kind = std::string(kind);
    info.id = std::move(resolved_id);
    info.state = ManagedObjectState::Draft;
    info.generation = 0;
    info.revision = 0;
    info.owner_mod_id = std::string(owner_mod_id);
    info.fields_json = std::move(fields_json);
    info.ir_json = std::move(ir_json);
    info.assets_json = std::string(assets_json);
    objects_.emplace(handle, std::move(info));
    return handle;
}

bool ParserExtensionService::get_object_field(uint64_t handle,
                                              const std::vector<std::string>& path,
                                              std::string& out_value_json,
                                              std::string* out_error) const {
    ManagedObjectInfo copy;
    {
        std::lock_guard lock(mutex_);
        auto it = objects_.find(handle);
        if (it == objects_.end() || !it->second.valid ||
            it->second.state == ManagedObjectState::Invalidated ||
            it->second.state == ManagedObjectState::Released) {
            if (out_error) *out_error = "Object handle is invalid or expired";
            return false;
        }
        copy = it->second;
    }
    auto parsed = json::parse(copy.fields_json);
    if (!parsed || !parsed->is_obj()) {
        if (out_error) *out_error = "Object fields storage is unavailable";
        return false;
    }
    const JsonVal* found = nullptr;
    if (navigate_path_const(*parsed, path, found) && found) {
        out_value_json = json::serialize(*found);
        return true;
    }
    if (path.size() == 1) {
        std::lock_guard lock(mutex_);
        for (const auto& f : fields_) {
            if (f.spec.target == copy.kind && f.spec.key == path[0] && !f.spec.default_json.empty()) {
                out_value_json = f.spec.default_json;
                return true;
            }
        }
    }
    return false;
}

bool ParserExtensionService::set_object_field(std::string_view caller_mod_id,
                                              uint64_t handle,
                                              const std::vector<std::string>& path,
                                              std::string_view value_json,
                                              std::string* out_error) {
    std::string verr;
    auto parsed_val = json::parse(value_json, &verr);
    if (!parsed_val) {
        if (out_error) *out_error = "Invalid field value JSON: " + verr;
        return false;
    }

    std::lock_guard lock(mutex_);
    auto it = objects_.find(handle);
    if (it == objects_.end() || !it->second.valid ||
        it->second.state == ManagedObjectState::Invalidated ||
        it->second.state == ManagedObjectState::Released) {
        if (out_error) *out_error = "Object handle is invalid or expired";
        return false;
    }
    auto& obj = it->second;
    if (!caller_mod_id.empty() && !obj.owner_mod_id.empty() && obj.owner_mod_id != caller_mod_id) {
        if (out_error) *out_error = "Refused: object handle belongs to another mod";
        return false;
    }
    if (obj.state == ManagedObjectState::Published) {
        if (out_error) *out_error = "Published object handle is read-only; create a new draft to modify";
        return false;
    }

    if (path.size() == 1) {
        for (const auto& f : fields_) {
            if (f.spec.target == obj.kind && f.spec.key == path[0]) {
                if (!f.spec.writable) {
                    if (out_error) *out_error = "Field '" + path[0] + "' is read-only";
                    return false;
                }
                std::string cerr;
                if (!check_field_constraints(*parsed_val, f.spec, cerr)) {
                    if (out_error) *out_error = cerr;
                    return false;
                }
            }
        }
    }

    auto fields_val = json::parse(obj.fields_json);
    if (!fields_val || !fields_val->is_obj()) fields_val = JsonVal{JsonObject{}};
    std::string serr;
    if (!set_path_mut(*fields_val, path, std::move(*parsed_val), serr)) {
        if (out_error) *out_error = serr;
        return false;
    }
    if (path.size() == 1 && path[0] == "id") {
        if (const auto* id_v = fields_val->find("id"); id_v && id_v->is_str()) {
            obj.id = id_v->as_str();
        }
    }
    obj.fields_json = json::serialize(*fields_val);
    if (obj.state == ManagedObjectState::Constructed) {
        obj.state = ManagedObjectState::Draft;
    }
    return true;
}

bool ParserExtensionService::construct_object(std::string_view caller_mod_id,
                                              uint64_t handle,
                                              std::string* out_error) {
    ManagedObjectInfo copy;
    {
        std::lock_guard lock(mutex_);
        auto it = objects_.find(handle);
        if (it == objects_.end() || !it->second.valid ||
            it->second.state == ManagedObjectState::Invalidated ||
            it->second.state == ManagedObjectState::Released) {
            if (out_error) *out_error = "Object handle is invalid or expired";
            return false;
        }
        if (!caller_mod_id.empty() && !it->second.owner_mod_id.empty() && it->second.owner_mod_id != caller_mod_id) {
            if (out_error) *out_error = "Refused: object handle belongs to another mod";
            return false;
        }
        if (it->second.state == ManagedObjectState::Published) {
            if (out_error) *out_error = "Object is already published";
            return false;
        }
        copy = it->second;
    }

    auto fields_val = json::parse(copy.fields_json);
    if (!fields_val || !fields_val->is_obj()) {
        if (out_error) *out_error = "Object fields must be a JSON object";
        return false;
    }
    auto& fobj = std::get<JsonObject>(fields_val->v);
    if (copy.id.empty()) {
        if (const auto* id_v = find_obj_field(fobj, "id"); id_v && id_v->is_str()) copy.id = id_v->as_str();
    } else if (!find_obj_field(fobj, "id")) {
        upsert_obj_field(fobj, "id", JsonVal{copy.id});
    }

    if ((copy.kind == "song" || copy.kind == "pack" || copy.kind == "unlock_rule") && copy.id.empty()) {
        if (out_error) *out_error = "Object of kind '" + copy.kind + "' requires non-empty id";
        return false;
    }

    ParserSourceContext ctx;
    ctx.target = (copy.kind == "unlock_rule") ? "unlocks" : copy.kind;
    ctx.origin = "object_construct";
    ctx.record_id = copy.id;
    ctx.owner_mod_id = copy.owner_mod_id;

    JsonVal ir;
    if (!copy.ir_json.empty()) {
        if (auto existing_ir = json::parse(copy.ir_json); existing_ir && existing_ir->is_obj()) {
            ir = std::move(*existing_ir);
        }
    }
    if (!ir.is_obj()) {
        ir = make_empty_ir(ctx.target, copy.id, ctx, "object_construct");
    }
    auto& ir_obj = std::get<JsonObject>(ir.v);
    upsert_obj_field(ir_obj, "id", JsonVal{copy.id});
    upsert_obj_field(ir_obj, "fields", *fields_val);

    JsonArray refs;
    if (copy.kind == "song") {
        if (const auto* set_v = find_obj_field(fobj, "set"); set_v && set_v->is_str() && !set_v->as_str().empty()) {
            JsonObject ref;
            ref.emplace_back("kind", JsonVal{std::string("pack")});
            ref.emplace_back("id", JsonVal{set_v->as_str()});
            ref.emplace_back("field", JsonVal{std::string("set")});
            refs.emplace_back(std::move(ref));
        }
        if (const auto* diffs = find_obj_field(fobj, "difficulties"); diffs && diffs->is_arr()) {
            upsert_obj_field(ir_obj, "children", *diffs);
        }
    } else if (copy.kind == "pack") {
        if (const auto* pp = find_obj_field(fobj, "pack_parent"); pp && pp->is_str() && !pp->as_str().empty()) {
            JsonObject ref;
            ref.emplace_back("kind", JsonVal{std::string("pack")});
            ref.emplace_back("id", JsonVal{pp->as_str()});
            ref.emplace_back("field", JsonVal{std::string("pack_parent")});
            refs.emplace_back(std::move(ref));
        }
    }
    upsert_obj_field(ir_obj, "refs", JsonVal{std::move(refs)});

    std::string ir_str = json::serialize(ir);
    std::vector<ParserDiagnosticItem> diags;
    normalize_and_enrich_ir(ctx.target, ctx, ir_str, diags);
    for (const auto& d : diags) {
        if (d.severity == "error") {
            if (out_error) *out_error = d.message;
            return false;
        }
    }

    auto updated_ir = json::parse(ir_str);
    std::string updated_fields = copy.fields_json;
    if (updated_ir && updated_ir->is_obj()) {
        if (const auto* nf = updated_ir->find("fields"); nf && nf->is_obj()) {
            updated_fields = json::serialize(*nf);
        }
    }

    std::lock_guard lock(mutex_);
    auto it = objects_.find(handle);
    if (it == objects_.end() || !it->second.valid ||
        it->second.state == ManagedObjectState::Invalidated ||
        it->second.state == ManagedObjectState::Released) {
        if (out_error) *out_error = "Object handle expired during construction";
        return false;
    }
    it->second.id = copy.id;
    it->second.fields_json = std::move(updated_fields);
    it->second.ir_json = std::move(ir_str);
    it->second.state = ManagedObjectState::Constructed;
    return true;
}

ManagedObjectValidateResult ParserExtensionService::validate_object(
    uint64_t handle,
    std::function<std::vector<ParserDiagnosticItem>(const ManagedObjectInfo&)> backend_validator) {
    ManagedObjectValidateResult res;
    ManagedObjectInfo copy;
    {
        std::lock_guard lock(mutex_);
        auto it = objects_.find(handle);
        if (it == objects_.end() || !it->second.valid ||
            it->second.state == ManagedObjectState::Invalidated ||
            it->second.state == ManagedObjectState::Released) {
            res.ok = false;
            res.state = (it != objects_.end()) ? it->second.state : ManagedObjectState::Released;
            res.issues.push_back(ParserDiagnosticItem{
                .code = "invalid_handle", .severity = "error", .stage = "validate",
                .message = "Object handle is invalid or expired"});
            return res;
        }
        copy = it->second;
    }
    res.state = copy.state;

    const std::string target = (copy.kind == "unlock_rule") ? "unlocks" : copy.kind;
    ParserSourceContext ctx;
    ctx.target = target;
    ctx.origin = "object_validate";
    ctx.record_id = copy.id;
    ctx.owner_mod_id = copy.owner_mod_id;

    if (!copy.ir_json.empty()) {
        auto val_issues = validate_ir(target, copy.ir_json, ctx);
        res.issues.insert(res.issues.end(), val_issues.begin(), val_issues.end());
    }
    if (backend_validator) {
        auto b_issues = backend_validator(copy);
        res.issues.insert(res.issues.end(), b_issues.begin(), b_issues.end());
    }

    res.ok = std::none_of(res.issues.begin(), res.issues.end(),
                          [](const ParserDiagnosticItem& d) { return d.severity == "error"; });
    return res;
}

ManagedObjectPublishResult ParserExtensionService::publish_object(std::string_view caller_mod_id,
                                                                  uint64_t handle,
                                                                  ObjectPublisherFn publisher,
                                                                  bool auto_construct) {
    ManagedObjectPublishResult res;
    res.handle = handle;
    ManagedObjectInfo copy;
    {
        std::lock_guard lock(mutex_);
        auto it = objects_.find(handle);
        if (it == objects_.end() || !it->second.valid ||
            it->second.state == ManagedObjectState::Invalidated ||
            it->second.state == ManagedObjectState::Released) {
            res.ok = false;
            res.state = (it != objects_.end()) ? it->second.state : ManagedObjectState::Released;
            res.error = "Object handle is invalid or expired";
            res.issues.push_back(ParserDiagnosticItem{
                .code = "invalid_handle", .severity = "error", .stage = "publish", .message = res.error});
            return res;
        }
        if (!caller_mod_id.empty() && !it->second.owner_mod_id.empty() && it->second.owner_mod_id != caller_mod_id) {
            res.ok = false;
            res.state = it->second.state;
            res.error = "Refused: object handle belongs to another mod";
            return res;
        }
        copy = it->second;
    }

    res.kind = copy.kind;
    res.id = copy.id;
    if (copy.state == ManagedObjectState::Published) {
        res.ok = false;
        res.state = ManagedObjectState::Published;
        res.error = "Object handle is already published";
        return res;
    }
    if (copy.state == ManagedObjectState::Draft) {
        if (!auto_construct) {
            res.ok = false;
            res.state = ManagedObjectState::Draft;
            res.error = "Object must be constructed with ark.object.construct() before publish";
            return res;
        }
        std::string cerr;
        if (!construct_object(caller_mod_id, handle, &cerr)) {
            res.ok = false;
            res.state = ManagedObjectState::Draft;
            res.error = cerr;
            return res;
        }
        copy = inspect_object(handle);
    }

    auto val = validate_object(handle);
    if (!val.ok) {
        res.ok = false;
        res.state = copy.state;
        res.issues = std::move(val.issues);
        res.error = !res.issues.empty() ? res.issues.front().message : "Object validation failed";
        return res;
    }

    if (!publisher) {
        res.ok = false;
        res.state = copy.state;
        res.error = "No publish backend available for kind '" + copy.kind + "'";
        return res;
    }

    auto pub = publisher(copy, /*auto_validate=*/true);
    if (!pub.ok) {
        res.ok = false;
        res.state = copy.state;
        res.rolled_back = pub.rolled_back;
        res.error = pub.error.empty() ? "Object publish failed" : pub.error;
        res.issues = std::move(pub.issues);
        record_failure(ParserDiagnosticItem{
            .code = "publish_failed", .severity = "error", .stage = "publish",
            .target = copy.kind, .record_id = copy.id, .owner_mod_id = copy.owner_mod_id,
            .message = res.error});
        return res;
    }

    const std::string final_fields = pub.normalized_fields_json.empty() ? copy.fields_json : pub.normalized_fields_json;
    const uint64_t final_handle = notify_object_published(
        copy.kind, copy.id, final_fields, pub.revision, copy.owner_mod_id, handle);
    const auto updated = inspect_object(final_handle);
    res.ok = true;
    res.handle = final_handle;
    res.kind = updated.kind;
    res.id = updated.id;
    res.state = ManagedObjectState::Published;
    res.generation = updated.generation;
    res.revision = pub.revision;
    return res;
}

bool ParserExtensionService::release_object(std::string_view caller_mod_id, uint64_t handle) {
    std::lock_guard lock(mutex_);
    auto it = objects_.find(handle);
    if (it == objects_.end() || !it->second.valid) return false;
    if (!caller_mod_id.empty() && !it->second.owner_mod_id.empty() && it->second.owner_mod_id != caller_mod_id) {
        return false;
    }
    if (it->second.state == ManagedObjectState::Published) {
        return false;
    }
    it->second.state = ManagedObjectState::Released;
    it->second.valid = false;
    it->second.fields_json.clear();
    it->second.ir_json.clear();
    it->second.assets_json.clear();
    return true;
}

ManagedObjectInfo ParserExtensionService::inspect_object(uint64_t handle) const {
    std::lock_guard lock(mutex_);
    auto it = objects_.find(handle);
    if (it == objects_.end()) {
        ManagedObjectInfo invalid;
        invalid.handle = handle;
        invalid.valid = false;
        invalid.state = ManagedObjectState::Released;
        return invalid;
    }
    return it->second;
}

uint64_t ParserExtensionService::notify_object_published(std::string_view kind,
                                                         std::string_view object_id,
                                                         std::string_view fields_json,
                                                         uint64_t revision,
                                                         std::string_view owner_mod_id,
                                                         uint64_t existing_handle) {
    ManagedObjectInfo published_info;
    std::vector<ObjectCreatedEntry> listeners;
    {
        std::lock_guard lock(mutex_);
        const auto key = std::make_pair(std::string(kind), std::string(object_id));
        if (auto prev_it = active_published_handles_.find(key); prev_it != active_published_handles_.end()) {
            const uint64_t old_h = prev_it->second;
            if (old_h != existing_handle) {
                if (auto obj_it = objects_.find(old_h); obj_it != objects_.end()) {
                    obj_it->second.state = ManagedObjectState::Invalidated;
                    obj_it->second.valid = false;
                }
            }
        }
        const uint64_t gen = ++object_generations_[key];
        uint64_t h = existing_handle;
        if (h == 0 || !objects_.contains(h)) {
            h = next_object_handle_++;
            ManagedObjectInfo info;
            info.handle = h;
            info.kind = std::string(kind);
            info.id = std::string(object_id);
            info.owner_mod_id = std::string(owner_mod_id);
            objects_.emplace(h, std::move(info));
        }
        auto& rec = objects_[h];
        rec.valid = true;
        rec.state = ManagedObjectState::Published;
        rec.generation = gen;
        rec.revision = revision;
        if (!fields_json.empty()) rec.fields_json.assign(fields_json);
        if (!owner_mod_id.empty()) rec.owner_mod_id.assign(owner_mod_id);
        active_published_handles_[key] = h;
        published_info = rec;

        for (const auto& l : object_created_) {
            if (matches_target(l.target, kind)) listeners.push_back(l);
        }
    }

    for (const auto& l : listeners) {
        if (l.fn) l.fn(published_info);
    }
    return published_info.handle;
}

void ParserExtensionService::invalidate_objects(std::string_view kind, std::string_view object_id) {
    std::lock_guard lock(mutex_);
    const auto key = std::make_pair(std::string(kind), std::string(object_id));
    if (auto it = active_published_handles_.find(key); it != active_published_handles_.end()) {
        if (auto obj_it = objects_.find(it->second); obj_it != objects_.end()) {
            obj_it->second.state = ManagedObjectState::Invalidated;
            obj_it->second.valid = false;
        }
        active_published_handles_.erase(it);
    }
}

uint64_t ParserExtensionService::active_object_handle(std::string_view kind, std::string_view object_id) const {
    std::lock_guard lock(mutex_);
    const auto key = std::make_pair(std::string(kind), std::string(object_id));
    if (auto it = active_published_handles_.find(key); it != active_published_handles_.end()) {
        return it->second;
    }
    return 0;
}

} // namespace ark::runtime
