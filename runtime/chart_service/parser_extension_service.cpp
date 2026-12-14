#include "chart_service/parser_extension_internal.hpp"

#include <algorithm>

namespace ark::runtime {

using namespace parser_ext_detail;

thread_local ParserExtensionService::ActivePassFrame* ParserExtensionService::tls_active_pass_ = nullptr;

ParserExtensionService::ParserExtensionService(core::ILogger* logger)
    : logger_(logger) {}

bool ParserExtensionService::is_supported_target(std::string_view target) noexcept {
    return target == "song" || target == "pack" || target == "aff" || target == "unlocks";
}

void ParserExtensionService::refresh_fast_flags_locked() noexcept {
    const bool hooks = !handlers_.empty() || !decoders_.empty() || !grammars_.empty() ||
                       !before_parse_.empty() || !after_parse_.empty() ||
                       !tokenizers_.empty() || !statements_.empty() || !unknowns_.empty() ||
                       !fields_.empty() || !validators_.empty();
    any_hooks_.store(hooks, std::memory_order_release);
    any_field_appliers_.store(!field_appliers_.empty(), std::memory_order_release);
}

void ParserExtensionService::record_failure(ParserDiagnosticItem diag) {
    {
        std::lock_guard lock(mutex_);
        diag.sequence = next_diag_seq_++;
        failures_.push_back(diag);
        while (failures_.size() > kMaxFailureHistory) failures_.pop_front();
    }
    dispatch_error(diag);
}

void ParserExtensionService::dispatch_error(const ParserDiagnosticItem& diag) {
    std::vector<ErrorEntry> snap;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : errors_) {
            if (matches_target(e.target, diag.target)) snap.push_back(e);
        }
    }
    for (const auto& e : snap) {
        if (e.fn) e.fn(diag);
    }
}

void ParserExtensionService::record_native_parse_call(std::string_view target) noexcept {
    std::lock_guard lock(mutex_);
    native_parse_calls_[std::string(target)] += 1;
}

void ParserExtensionService::reset_counters_for_test() {
    std::lock_guard lock(mutex_);
    native_parse_calls_.clear();
    replace_bypass_calls_.clear();
    failures_.clear();
}

uint64_t ParserExtensionService::register_handler(ParserHandlerSpec spec, ParserHandlerFn fn, std::string* out_error) {
    if (spec.owner_mod_id.empty() || !fn) {
        if (out_error) *out_error = "Handler requires owner_mod_id and callback";
        return 0;
    }
    if (!is_supported_target(spec.target)) {
        if (out_error) *out_error = "Unsupported parser target '" + spec.target + "' (expected song, pack, aff, or unlocks)";
        return 0;
    }
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    spec.handle = h;
    if (spec.name.empty()) spec.name = spec.owner_mod_id + ":" + spec.target + ":" + parser_mode_name(spec.mode);
    handlers_.push_back(HandlerEntry{std::move(spec), std::move(fn)});
    std::stable_sort(handlers_.begin(), handlers_.end(),
                     [](const HandlerEntry& a, const HandlerEntry& b) { return a.spec.priority > b.spec.priority; });
    refresh_fast_flags_locked();
    return h;
}

uint64_t ParserExtensionService::replace_parser(std::string_view owner_mod_id,
                                                std::string_view target,
                                                int32_t priority,
                                                std::vector<std::string> formats,
                                                ParserHandlerFn fn,
                                                std::string* out_error) {
    if (!is_supported_target(target)) {
        if (out_error) {
            *out_error = "Replace mode is not supported for target '" + std::string(target) +
                         "' (refusing silent downgrade to native parser)";
        }
        return 0;
    }
    ParserHandlerSpec spec;
    spec.owner_mod_id = std::string(owner_mod_id);
    spec.target = std::string(target);
    spec.mode = ParserMode::Replace;
    spec.priority = priority;
    spec.formats = std::move(formats);
    return register_handler(std::move(spec), std::move(fn), out_error);
}

bool ParserExtensionService::restore_handler(std::string_view owner_mod_id, uint64_t handle) {
    return unregister(owner_mod_id, handle);
}

size_t ParserExtensionService::restore_target(std::string_view owner_mod_id, std::string_view target) {
    if (owner_mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    const size_t before = handlers_.size();
    std::erase_if(handlers_, [&](const HandlerEntry& e) {
        return e.spec.owner_mod_id == owner_mod_id && (target.empty() || e.spec.target == target);
    });
    refresh_fast_flags_locked();
    return before - handlers_.size();
}

uint64_t ParserExtensionService::register_decoder(ParserDecoderSpec spec, DecoderFn fn, std::string* out_error) {
    if (spec.owner_mod_id.empty() || spec.format.empty() || !fn) {
        if (out_error) *out_error = "Decoder requires owner_mod_id, format, and callback";
        return 0;
    }
    if (spec.target != "*" && !is_supported_target(spec.target)) {
        if (out_error) *out_error = "Unsupported decoder target '" + spec.target + "'";
        return 0;
    }
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    spec.handle = h;
    decoders_.push_back(DecoderEntry{std::move(spec), std::move(fn)});
    std::stable_sort(decoders_.begin(), decoders_.end(),
                     [](const DecoderEntry& a, const DecoderEntry& b) { return a.spec.priority > b.spec.priority; });
    refresh_fast_flags_locked();
    return h;
}

uint64_t ParserExtensionService::register_tokenize(std::string_view owner_mod_id, std::string_view target,
                                                   int32_t priority, TokenizeFn fn) {
    if (owner_mod_id.empty() || !fn || (target != "*" && !is_supported_target(target))) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    tokenizers_.push_back(TokenizeEntry{h, std::string(owner_mod_id), std::string(target), priority, std::move(fn)});
    std::stable_sort(tokenizers_.begin(), tokenizers_.end(),
                     [](const TokenizeEntry& a, const TokenizeEntry& b) { return a.priority > b.priority; });
    refresh_fast_flags_locked();
    return h;
}

uint64_t ParserExtensionService::register_statement(std::string_view owner_mod_id, std::string_view target,
                                                    int32_t priority, StatementFn fn) {
    if (owner_mod_id.empty() || !fn || (target != "*" && !is_supported_target(target))) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    statements_.push_back(StatementEntry{h, std::string(owner_mod_id), std::string(target), priority, std::move(fn)});
    std::stable_sort(statements_.begin(), statements_.end(),
                     [](const StatementEntry& a, const StatementEntry& b) { return a.priority > b.priority; });
    refresh_fast_flags_locked();
    return h;
}

uint64_t ParserExtensionService::register_unknown(std::string_view owner_mod_id, std::string_view target,
                                                  int32_t priority, UnknownFn fn) {
    if (owner_mod_id.empty() || !fn || (target != "*" && !is_supported_target(target))) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    unknowns_.push_back(UnknownEntry{h, std::string(owner_mod_id), std::string(target), priority, std::move(fn)});
    std::stable_sort(unknowns_.begin(), unknowns_.end(),
                     [](const UnknownEntry& a, const UnknownEntry& b) { return a.priority > b.priority; });
    refresh_fast_flags_locked();
    return h;
}

uint64_t ParserExtensionService::register_error(std::string_view owner_mod_id, std::string_view target,
                                                int32_t priority, ErrorFn fn) {
    if (owner_mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    errors_.push_back(ErrorEntry{h, std::string(owner_mod_id),
                                 target.empty() ? std::string("*") : std::string(target), priority, std::move(fn)});
    std::stable_sort(errors_.begin(), errors_.end(),
                     [](const ErrorEntry& a, const ErrorEntry& b) { return a.priority > b.priority; });
    return h;
}

uint64_t ParserExtensionService::register_grammar(ParserGrammarSpec spec, std::string* out_error) {
    if (spec.owner_mod_id.empty() || spec.name.empty() || !is_supported_target(spec.target)) {
        if (out_error) *out_error = "Grammar requires owner_mod_id, name, and valid target";
        return 0;
    }
    std::lock_guard lock(mutex_);
    for (auto it = grammars_.begin(); it != grammars_.end(); ++it) {
        if (it->target != spec.target) continue;
        bool keyword_overlap = (it->name == spec.name);
        if (!keyword_overlap) {
            for (const auto& kw : spec.keywords) {
                if (std::find(it->keywords.begin(), it->keywords.end(), kw) != it->keywords.end()) {
                    keyword_overlap = true;
                    break;
                }
            }
        }
        if (keyword_overlap && it->owner_mod_id != spec.owner_mod_id) {
            if (spec.conflict_policy == "reject" || it->conflict_policy == "reject") {
                const std::string msg = "Grammar conflict on '" + spec.name + "' with mod '" + it->owner_mod_id + "'";
                conflicts_.push_back(ParserConflictRecord{
                    "grammar", spec.target, spec.name, it->owner_mod_id, spec.owner_mod_id, msg});
                if (out_error) *out_error = msg;
                return 0;
            }
            if (spec.conflict_policy == "override") {
                grammars_.erase(it);
                break;
            }
        } else if (it->name == spec.name && it->owner_mod_id == spec.owner_mod_id) {
            grammars_.erase(it);
            break;
        }
    }
    const uint64_t h = next_handle_++;
    spec.handle = h;
    grammars_.push_back(std::move(spec));
    std::stable_sort(grammars_.begin(), grammars_.end(),
                     [](const ParserGrammarSpec& a, const ParserGrammarSpec& b) { return a.priority > b.priority; });
    refresh_fast_flags_locked();
    return h;
}

uint64_t ParserExtensionService::register_before_parse(std::string_view owner_mod_id, std::string_view target,
                                                       int32_t priority, BeforeParseFn fn) {
    if (owner_mod_id.empty() || !fn || (target != "*" && !is_supported_target(target))) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    before_parse_.push_back(BeforeParseEntry{h, std::string(owner_mod_id), std::string(target), priority, std::move(fn)});
    std::stable_sort(before_parse_.begin(), before_parse_.end(),
                     [](const BeforeParseEntry& a, const BeforeParseEntry& b) { return a.priority > b.priority; });
    refresh_fast_flags_locked();
    return h;
}

uint64_t ParserExtensionService::register_after_parse(std::string_view owner_mod_id, std::string_view target,
                                                      int32_t priority, AfterParseFn fn) {
    if (owner_mod_id.empty() || !fn || (target != "*" && !is_supported_target(target))) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    after_parse_.push_back(AfterParseEntry{h, std::string(owner_mod_id), std::string(target), priority, std::move(fn)});
    std::stable_sort(after_parse_.begin(), after_parse_.end(),
                     [](const AfterParseEntry& a, const AfterParseEntry& b) { return a.priority > b.priority; });
    refresh_fast_flags_locked();
    return h;
}

bool ParserExtensionService::register_field(ParserFieldSpec spec, FieldMigrateFn migrate_fn, std::string* out_error) {
    if (spec.owner_mod_id.empty() || spec.target.empty() || spec.key.empty()) {
        if (out_error) *out_error = "register_field requires owner_mod_id, target, and key";
        return false;
    }
    if (!spec.default_json.empty()) {
        std::string derr;
        auto parsed = json::parse(spec.default_json, &derr);
        if (!parsed) {
            if (out_error) *out_error = "Invalid field default JSON: " + derr;
            return false;
        }
        std::string cerr;
        if (!check_field_constraints(*parsed, spec, cerr)) {
            if (out_error) *out_error = "Field default violates constraints: " + cerr;
            return false;
        }
    }
    std::lock_guard lock(mutex_);
    for (auto& existing : fields_) {
        if (existing.spec.target == spec.target && existing.spec.key == spec.key) {
            if (existing.spec.owner_mod_id != spec.owner_mod_id) {
                const std::string msg = "Field '" + spec.target + "." + spec.key +
                                        "' is already registered by mod '" + existing.spec.owner_mod_id + "'";
                conflicts_.push_back(ParserConflictRecord{
                    "field", spec.target, spec.key, existing.spec.owner_mod_id, spec.owner_mod_id, msg});
                if (out_error) *out_error = msg;
                return false;
            }
            existing.spec = std::move(spec);
            existing.migrate_fn = std::move(migrate_fn);
            refresh_fast_flags_locked();
            return true;
        }
    }
    fields_.push_back(FieldEntry{std::move(spec), std::move(migrate_fn)});
    refresh_fast_flags_locked();
    return true;
}

bool ParserExtensionService::register_type(ParserTypeSpec spec, std::string* out_error) {
    if (spec.owner_mod_id.empty() || spec.target.empty() || spec.name.empty()) {
        if (out_error) *out_error = "register_type requires owner_mod_id, target, and name";
        return false;
    }
    std::lock_guard lock(mutex_);
    for (auto& existing : types_) {
        if (existing.target == spec.target && existing.name == spec.name) {
            if (existing.owner_mod_id != spec.owner_mod_id) {
                const std::string msg = "Type '" + spec.target + ":" + spec.name +
                                        "' is already registered by mod '" + existing.owner_mod_id + "'";
                conflicts_.push_back(ParserConflictRecord{
                    "type", spec.target, spec.name, existing.owner_mod_id, spec.owner_mod_id, msg});
                if (out_error) *out_error = msg;
                return false;
            }
            existing = std::move(spec);
            return true;
        }
    }
    types_.push_back(std::move(spec));
    return true;
}

uint64_t ParserExtensionService::register_validator(std::string_view owner_mod_id, std::string_view target,
                                                    int32_t priority, ValidatorFn fn) {
    if (owner_mod_id.empty() || !fn || (target != "*" && !is_supported_target(target))) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    validators_.push_back(ValidatorEntry{h, std::string(owner_mod_id), std::string(target), priority, std::move(fn)});
    std::stable_sort(validators_.begin(), validators_.end(),
                     [](const ValidatorEntry& a, const ValidatorEntry& b) { return a.priority > b.priority; });
    refresh_fast_flags_locked();
    return h;
}

uint64_t ParserExtensionService::register_object_created(std::string_view owner_mod_id, std::string_view target,
                                                         int32_t priority, ObjectCreatedFn fn) {
    if (owner_mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    object_created_.push_back(ObjectCreatedEntry{
        h, std::string(owner_mod_id),
        target.empty() ? std::string("*") : std::string(target), priority, std::move(fn)});
    std::stable_sort(object_created_.begin(), object_created_.end(),
                     [](const ObjectCreatedEntry& a, const ObjectCreatedEntry& b) { return a.priority > b.priority; });
    return h;
}

uint64_t ParserExtensionService::register_field_apply(std::string_view owner_mod_id,
                                                      std::string_view target,
                                                      std::string_view field_key,
                                                      std::string_view consumer_stage,
                                                      int32_t priority,
                                                      FieldApplyFn fn) {
    if (owner_mod_id.empty() || target.empty() || field_key.empty() || consumer_stage.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    field_appliers_.push_back(FieldApplyEntry{
        h, std::string(owner_mod_id), std::string(target),
        std::string(field_key), std::string(consumer_stage), priority, std::move(fn)});
    std::stable_sort(field_appliers_.begin(), field_appliers_.end(),
                     [](const FieldApplyEntry& a, const FieldApplyEntry& b) { return a.priority > b.priority; });
    refresh_fast_flags_locked();
    return h;
}

bool ParserExtensionService::unregister(std::string_view owner_mod_id, uint64_t handle) {
    if (handle == 0) return false;
    std::lock_guard lock(mutex_);
    auto erase_handle = [&](auto& vec) -> bool {
        const size_t before = vec.size();
        std::erase_if(vec, [&](const auto& e) {
            return e.handle == handle && (owner_mod_id.empty() || e.owner_mod_id == owner_mod_id);
        });
        return vec.size() != before;
    };
    auto erase_spec_handle = [&](auto& vec) -> bool {
        const size_t before = vec.size();
        std::erase_if(vec, [&](const auto& e) {
            return e.spec.handle == handle && (owner_mod_id.empty() || e.spec.owner_mod_id == owner_mod_id);
        });
        return vec.size() != before;
    };
    const bool removed =
        erase_spec_handle(handlers_) || erase_spec_handle(decoders_) || erase_handle(grammars_) ||
        erase_handle(before_parse_) || erase_handle(after_parse_) ||
        erase_handle(tokenizers_) || erase_handle(statements_) || erase_handle(unknowns_) ||
        erase_handle(errors_) || erase_handle(validators_) ||
        erase_handle(object_created_) || erase_handle(field_appliers_);
    refresh_fast_flags_locked();
    return removed;
}

void ParserExtensionService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    std::lock_guard lock(mutex_);
    auto erase_mod = [&](auto& vec) {
        std::erase_if(vec, [&](const auto& e) { return e.owner_mod_id == mod_id; });
    };
    auto erase_spec_mod = [&](auto& vec) {
        std::erase_if(vec, [&](const auto& e) { return e.spec.owner_mod_id == mod_id; });
    };
    erase_spec_mod(handlers_);
    erase_spec_mod(decoders_);
    erase_mod(grammars_);
    erase_mod(before_parse_);
    erase_mod(after_parse_);
    erase_mod(tokenizers_);
    erase_mod(statements_);
    erase_mod(unknowns_);
    erase_mod(errors_);
    erase_spec_mod(fields_);
    erase_mod(types_);
    erase_mod(validators_);
    erase_mod(object_created_);
    erase_mod(field_appliers_);

    for (auto& [_, obj] : objects_) {
        if (obj.owner_mod_id == mod_id &&
            (obj.state == ManagedObjectState::Draft || obj.state == ManagedObjectState::Constructed)) {
            obj.state = ManagedObjectState::Released;
            obj.valid = false;
            obj.fields_json.clear();
            obj.ir_json.clear();
            obj.assets_json.clear();
        }
    }
    refresh_fast_flags_locked();
}

bool ParserExtensionService::has_hooks_for(std::string_view target) const noexcept {
    if (!any_hooks_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(mutex_);
    auto check_target = [&](const auto& vec) {
        return std::any_of(vec.begin(), vec.end(), [&](const auto& e) { return matches_target(e.target, target); });
    };
    auto check_spec_target = [&](const auto& vec) {
        return std::any_of(vec.begin(), vec.end(), [&](const auto& e) { return matches_target(e.spec.target, target); });
    };
    return check_spec_target(handlers_) || check_spec_target(decoders_) ||
           check_target(grammars_) || check_target(before_parse_) || check_target(after_parse_) ||
           check_target(tokenizers_) || check_target(statements_) || check_target(unknowns_) ||
           check_spec_target(fields_) || check_target(validators_);
}

bool ParserExtensionService::has_field_appliers(std::string_view target,
                                                std::string_view consumer_stage) const noexcept {
    if (!any_field_appliers_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(mutex_);
    return std::any_of(field_appliers_.begin(), field_appliers_.end(), [&](const FieldApplyEntry& e) {
        return matches_target(e.target, target) &&
               (e.consumer_stage == "*" || e.consumer_stage == consumer_stage);
    });
}

std::vector<ParserHandlerSpec> ParserExtensionService::list_handlers(std::string_view target) const {
    std::lock_guard lock(mutex_);
    std::vector<ParserHandlerSpec> out;
    for (const auto& h : handlers_) {
        if (target.empty() || h.spec.target == target) out.push_back(h.spec);
    }
    return out;
}

std::vector<ParserDecoderSpec> ParserExtensionService::list_decoders(std::string_view target) const {
    std::lock_guard lock(mutex_);
    std::vector<ParserDecoderSpec> out;
    for (const auto& d : decoders_) {
        if (target.empty() || matches_target(d.spec.target, target)) out.push_back(d.spec);
    }
    return out;
}

std::vector<ParserGrammarSpec> ParserExtensionService::list_grammars(std::string_view target) const {
    std::lock_guard lock(mutex_);
    std::vector<ParserGrammarSpec> out;
    for (const auto& g : grammars_) {
        if (target.empty() || g.target == target) out.push_back(g);
    }
    return out;
}

std::vector<ParserFieldSpec> ParserExtensionService::list_fields(std::string_view target) const {
    std::lock_guard lock(mutex_);
    std::vector<ParserFieldSpec> out;
    for (const auto& f : fields_) {
        if (target.empty() || f.spec.target == target) out.push_back(f.spec);
    }
    return out;
}

std::vector<ParserTypeSpec> ParserExtensionService::list_types(std::string_view target) const {
    std::lock_guard lock(mutex_);
    std::vector<ParserTypeSpec> out;
    for (const auto& t : types_) {
        if (target.empty() || t.target == target) out.push_back(t);
    }
    return out;
}

ParserTargetDescription ParserExtensionService::describe_target(
    std::string_view target, const ParserRuntimeCapabilities& caps) const {
    ParserTargetDescription d;
    d.target = std::string(target);
    d.output_ir_kind = std::string(target);
    if (target == "song" || target == "pack") {
        d.input_formats = {"json"};
        d.supports_native_independent_construct = !caps.live_catalog_hooks;
        d.layers = {
            {"lex", "supported", "JSON tokenizer and pluggable format decoders"},
            {"parse", "supported", "Observe/Transform/Extend/Replace producing Unified IR"},
            {"compile_construct", caps.live_catalog_hooks ? "partial" : "host_only",
             caps.live_catalog_hooks
                 ? "Managed ark.object builds IR; native SongDatabase entry uses host parser adapter"
                 : "Managed ark.object constructs catalog record directly from IR without text re-parse"},
            {"logic", caps.song_select_available ? "supported" : "host_only",
             "Catalog overlay, SongSelect view model, and before_launch consumers"},
            {"render", caps.live_catalog_hooks ? "partial" : "unsupported",
             caps.live_catalog_hooks
                 ? "SongSelectionCell post-update callback; custom rendering requires Mod UI/hooks"
                 : "Host build has no native game renderer"},
            {"judgement", "unsupported", "Metadata records do not define note judgement"},
            {"lifecycle", "supported", "Generation-tracked handles, atomic publish, invalidation, rollback"},
        };
        if (caps.live_catalog_hooks) {
            d.limitations.push_back(
                "Native SongDatabase::parseSonglist/parsePacklist still serializes normalized JSON into TempCatalogue on device.");
        }
    } else if (target == "aff") {
        d.input_formats = {"aff"};
        d.supports_native_independent_construct = false;
        d.layers = {
            {"lex", "supported", "AffDocument parser, source spans, and on_tokenize/decoder hooks"},
            {"parse", "supported", "Observe/Transform/Extend/Replace producing Unified AFF IR"},
            {"compile_construct", caps.chart_ast_parse_hooked ? "partial" : "host_only",
             caps.chart_ast_parse_hooked
                 ? "Native AST hooks installed; independent native AST construction from arbitrary IR is partial"
                 : "Host AffDocument construction from IR; native AST hooks not installed"},
            {"logic", caps.chart_logic_hooked ? "partial" : "host_only",
             caps.chart_logic_hooked ? "LogicChart pre/post build hooks available" : "LogicChart hooks not installed"},
            {"render", caps.chart_render_hooked ? "partial" : "unsupported",
             caps.chart_render_hooked ? "RenderArcTap and opacity hooks available; custom event renderers are Mod-provided"
                                      : "Native render hooks not installed"},
            {"judgement", "unsupported", "New AFF event types require explicit custom note pipeline judgement hooks"},
            {"lifecycle", "supported", "Generation-tracked chart handles invalidated on rebuild and destroy"},
        };
        d.limitations.push_back(
            "Replacing AFF parsing delivers Unified IR and AffDocument; custom note logic/render/judgement must be wired separately.");
    } else if (target == "unlocks") {
        d.input_formats = {"json"};
        d.supports_native_independent_construct = true;
        d.layers = {
            {"lex", "supported", "JSON decoder and custom format decoders"},
            {"parse", "supported", "Observe/Transform/Extend/Replace producing Unified unlock IR"},
            {"compile_construct", "supported", "Direct CustomUnlockRule construction for custom content"},
            {"logic", "supported", "CatalogService custom unlock evaluation (official DRM boundary preserved)"},
            {"render", "unsupported", "Unlock UI presentation is controlled by game or Mod UI"},
            {"judgement", "unsupported", "Not applicable to unlock rules"},
            {"lifecycle", "supported", "Owner-scoped rules with mod unload cleanup"},
        };
        d.limitations.push_back("Custom unlock rules govern custom/sandbox content only; official DRM is untouched.");
    } else {
        d.supports_observe = false;
        d.supports_transform = false;
        d.supports_extend = false;
        d.supports_replace = false;
        d.limitations.push_back("Unsupported target '" + std::string(target) + "'");
    }

    std::lock_guard lock(mutex_);
    for (const auto& dec : decoders_) {
        if (matches_target(dec.spec.target, target) &&
            std::find(d.input_formats.begin(), d.input_formats.end(), dec.spec.format) == d.input_formats.end()) {
            d.input_formats.push_back(dec.spec.format);
        }
    }
    return d;
}

ParserDiagnosticsSnapshot ParserExtensionService::get_diagnostics(const ParserRuntimeCapabilities& caps) const {
    ParserDiagnosticsSnapshot snap;
    for (const char* t : {"song", "pack", "aff", "unlocks"}) {
        snap.targets.push_back(describe_target(t, caps));
    }

    std::lock_guard lock(mutex_);
    snap.native_parse_calls = native_parse_calls_;
    snap.replace_bypass_calls = replace_bypass_calls_;
    snap.conflicts = conflicts_;
    snap.failures.assign(failures_.begin(), failures_.end());
    snap.handler_count = handlers_.size();
    snap.decoder_count = decoders_.size();
    snap.grammar_count = grammars_.size();
    snap.before_parse_count = before_parse_.size();
    snap.after_parse_count = after_parse_.size();
    snap.field_count = fields_.size();
    snap.type_count = types_.size();
    snap.validator_count = validators_.size();
    snap.object_created_count = object_created_.size();
    snap.field_applier_count = field_appliers_.size();

    for (const auto& [_, obj] : objects_) {
        if (obj.valid && (obj.state == ManagedObjectState::Draft ||
                          obj.state == ManagedObjectState::Constructed ||
                          obj.state == ManagedObjectState::Published)) {
            ++snap.active_handle_count;
        }
    }

    for (const auto& f : fields_) {
        const bool consumed = std::any_of(field_appliers_.begin(), field_appliers_.end(),
                                          [&](const FieldApplyEntry& a) {
                                              return matches_target(a.target, f.spec.target) &&
                                                     (a.field_key == "*" || a.field_key == f.spec.key);
                                          });
        if (!consumed) snap.unconsumed_fields.push_back(f.spec);
    }

    for (const auto& t : types_) {
        bool met = true;
        for (const auto& req_cap : t.required_capabilities) {
            if (!caps.provided_capabilities.contains(req_cap)) {
                met = false;
                break;
            }
        }
        if (!met) snap.unmet_types.push_back(t);
    }
    return snap;
}

} // namespace ark::runtime
