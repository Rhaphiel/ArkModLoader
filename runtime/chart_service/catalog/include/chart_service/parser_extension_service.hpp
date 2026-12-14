#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "chart_service/parser_extension_port.hpp"

namespace ark::runtime {

struct ParserHandlerSpec {
    uint64_t handle = 0;
    std::string owner_mod_id;
    std::string name;
    std::string target; // "song" | "pack" | "aff" | "unlocks"
    ParserMode mode = ParserMode::Observe;
    int32_t priority = 0;
    std::vector<std::string> formats;
};

struct ParserDecoderSpec {
    uint64_t handle = 0;
    std::string owner_mod_id;
    std::string target;
    std::string format;
    int32_t priority = 0;
};

struct ParserGrammarSpec {
    uint64_t handle = 0;
    std::string owner_mod_id;
    std::string target;
    std::string name;
    std::vector<std::string> keywords;
    std::string conflict_policy = "reject"; // "reject" | "override" | "priority"
    int32_t priority = 0;
};

struct ParserFieldSpec {
    std::string owner_mod_id;
    std::string target; // "song" | "pack" | "difficulty" | "aff_header" | "unlock_rule"
    std::string key;
    std::string type = "any"; // "string" | "number" | "integer" | "boolean" | "table" | "array" | "any"
    std::string default_json; // empty if no default
    int32_t version = 1;
    std::string scope = "custom_only"; // "custom_only" | "all"
    bool writable = true;
    bool required = false;
    bool apply_default = true;
    std::optional<double> min_val;
    std::optional<double> max_val;
    std::vector<std::string> enum_values;
    std::string rename_from; // declarative migration: copy/rename from legacy key
};

struct ParserTypeSpec {
    std::string owner_mod_id;
    std::string target; // "song" | "pack" | "aff_event" | "aff_header" | "unlock_condition"
    std::string name;
    std::vector<std::string> required_capabilities;
    std::string consumer_stage;
    std::string doc;
};

struct ParserConflictRecord {
    std::string kind; // "field" | "type" | "grammar"
    std::string target;
    std::string key;
    std::string existing_owner;
    std::string attempted_owner;
    std::string message;
};

struct ParserLayerSupport {
    std::string layer;  // "lex" | "parse" | "compile_construct" | "logic" | "render" | "judgement" | "lifecycle"
    std::string status; // "supported" | "host_only" | "partial" | "unsupported"
    std::string detail;
};

struct ParserTargetDescription {
    std::string target;
    int32_t ir_version = 1;
    std::vector<std::string> input_formats;
    std::string output_ir_kind;
    bool supports_observe = true;
    bool supports_transform = true;
    bool supports_extend = true;
    bool supports_replace = true;
    bool supports_native_independent_construct = false;
    std::vector<ParserLayerSupport> layers;
    std::vector<std::string> limitations;
};

struct ParserDiagnosticsSnapshot {
    std::unordered_map<std::string, uint64_t> native_parse_calls;
    std::unordered_map<std::string, uint64_t> replace_bypass_calls;
    std::vector<ParserTargetDescription> targets;
    std::vector<ParserConflictRecord> conflicts;
    std::vector<ParserFieldSpec> unconsumed_fields;
    std::vector<ParserTypeSpec> unmet_types;
    std::vector<ParserDiagnosticItem> failures;
    size_t handler_count = 0;
    size_t decoder_count = 0;
    size_t grammar_count = 0;
    size_t before_parse_count = 0;
    size_t after_parse_count = 0;
    size_t field_count = 0;
    size_t type_count = 0;
    size_t validator_count = 0;
    size_t object_created_count = 0;
    size_t field_applier_count = 0;
    size_t active_handle_count = 0;
};

struct ManagedObjectInfo {
    bool valid = false;
    uint64_t handle = 0;
    std::string kind;
    std::string id;
    ManagedObjectState state = ManagedObjectState::Released;
    uint64_t generation = 0;
    uint64_t revision = 0;
    std::string owner_mod_id;
    std::string fields_json;
    std::string ir_json;
    std::string assets_json;
};

struct ManagedObjectPublishResult {
    bool ok = false;
    uint64_t handle = 0;
    std::string kind;
    std::string id;
    ManagedObjectState state = ManagedObjectState::Draft;
    uint64_t generation = 0;
    uint64_t revision = 0;
    bool rolled_back = false;
    std::string error;
    std::vector<ParserDiagnosticItem> issues;
};

struct ManagedObjectValidateResult {
    bool ok = false;
    ManagedObjectState state = ManagedObjectState::Draft;
    std::vector<ParserDiagnosticItem> issues;
};

struct UnknownSegmentResult {
    std::string action = "keep"; // "keep" | "transform" | "reject" | "delegate"
    std::string replacement_json;
    std::string reason;
};

struct ParserRuntimeCapabilities {
    bool live_catalog_hooks = false;
    bool chart_pipeline_installed = false;
    bool chart_aff_parse_hooked = false;
    bool chart_ast_parse_hooked = false;
    bool chart_logic_hooked = false;
    bool chart_render_hooked = false;
    bool song_select_available = false;
    std::set<std::string> provided_capabilities;
};

/**
 * Unified Parser Replacement, Unified IR, Extension Registry, Controlled Object Lifecycle,
 * and Real Consumer Field Application Service (100% Lua-free core service).
 */
class ParserExtensionService final : public IParserExtensionPort {
public:
    /* Callback types (wrapped cleanly by Lua projection or native callers) */
    struct HandlerCallbackResult {
        bool ok = true;
        bool handled = false;
        bool is_ir = false;
        std::string output; // replacement text or Unified IR JSON
        std::string error;
    };
    using ParserHandlerFn = std::function<HandlerCallbackResult(
        std::string_view input, const ParserSourceContext& ctx)>;

    struct DecoderCallbackResult {
        bool ok = true;
        bool matched = false;
        bool is_ir = false;
        std::string output; // decoded text or Unified IR JSON
        std::string error;
    };
    using DecoderFn = std::function<DecoderCallbackResult(
        std::string_view raw_bytes, const ParserSourceContext& ctx)>;

    using BeforeParseFn = std::function<std::optional<std::string>(
        std::string_view text, const ParserSourceContext& ctx, std::string* out_err)>;
    using AfterParseFn = std::function<std::optional<std::string>(
        std::string_view ir_json, const ParserSourceContext& ctx, std::string* out_err)>;
    using TokenizeFn = std::function<std::optional<std::string>(
        std::string_view text, const ParserSourceContext& ctx, std::string* out_err)>;
    using StatementFn = std::function<std::optional<std::string>(
        std::string_view statement_json, const ParserSourceContext& ctx, std::string* out_err)>;
    using UnknownFn = std::function<UnknownSegmentResult(
        std::string_view segment_json, const ParserSourceContext& ctx, std::string* out_err)>;
    using ErrorFn = std::function<void(const ParserDiagnosticItem& diag)>;
    using FieldMigrateFn = std::function<std::optional<std::string>(
        std::string_view old_val_json, std::string_view record_json, const ParserSourceContext& ctx, std::string* out_err)>;
    using ValidatorFn = std::function<std::vector<ParserDiagnosticItem>(
        std::string_view ir_json, const ParserSourceContext& ctx, std::string* out_err)>;
    using ObjectCreatedFn = std::function<void(const ManagedObjectInfo& info)>;

    struct FieldApplyOutcome {
        bool ok = true;
        std::string result_json;
        std::string error;
    };
    using FieldApplyFn = std::function<FieldApplyOutcome(
        std::string_view value_json, std::string_view context_json)>;

    struct PublishBackendResult {
        bool ok = false;
        bool rolled_back = false;
        uint64_t revision = 0;
        std::string normalized_fields_json;
        std::string error;
        std::vector<ParserDiagnosticItem> issues;
    };
    using ObjectPublisherFn = std::function<PublishBackendResult(
        const ManagedObjectInfo& obj, bool auto_validate)>;

    explicit ParserExtensionService(core::ILogger* logger = nullptr);
    ~ParserExtensionService() override = default;

    ParserExtensionService(const ParserExtensionService&) = delete;
    ParserExtensionService& operator=(const ParserExtensionService&) = delete;

    [[nodiscard]] static bool is_supported_target(std::string_view target) noexcept;

    /* Parser Management (PARSER_REPLACEMENT.md) */
    uint64_t register_handler(ParserHandlerSpec spec, ParserHandlerFn fn, std::string* out_error = nullptr);
    uint64_t replace_parser(std::string_view owner_mod_id,
                            std::string_view target,
                            int32_t priority,
                            std::vector<std::string> formats,
                            ParserHandlerFn fn,
                            std::string* out_error = nullptr);
    bool restore_handler(std::string_view owner_mod_id, uint64_t handle);
    size_t restore_target(std::string_view owner_mod_id, std::string_view target);

    /* Explicit delegation inside active pass (recursion & duplicate-call protected) */
    ParserRecordProcessResult call_original(uint64_t pass_id,
                                            std::optional<std::string_view> override_input = std::nullopt);
    ParserRecordProcessResult call_next(uint64_t pass_id,
                                        std::optional<std::string_view> override_input = std::nullopt);

    /* Parsing Process Hooks */
    uint64_t register_decoder(ParserDecoderSpec spec, DecoderFn fn, std::string* out_error = nullptr);
    uint64_t register_tokenize(std::string_view owner_mod_id, std::string_view target,
                               int32_t priority, TokenizeFn fn);
    uint64_t register_statement(std::string_view owner_mod_id, std::string_view target,
                                int32_t priority, StatementFn fn);
    uint64_t register_unknown(std::string_view owner_mod_id, std::string_view target,
                              int32_t priority, UnknownFn fn);
    uint64_t register_error(std::string_view owner_mod_id, std::string_view target,
                            int32_t priority, ErrorFn fn);
    uint64_t register_grammar(ParserGrammarSpec spec, std::string* out_error = nullptr);

    /* E2 Core Hooks & Registries */
    uint64_t register_before_parse(std::string_view owner_mod_id, std::string_view target,
                                   int32_t priority, BeforeParseFn fn);
    uint64_t register_after_parse(std::string_view owner_mod_id, std::string_view target,
                                  int32_t priority, AfterParseFn fn);
    bool register_field(ParserFieldSpec spec, FieldMigrateFn migrate_fn = {}, std::string* out_error = nullptr);
    bool register_type(ParserTypeSpec spec, std::string* out_error = nullptr);
    uint64_t register_validator(std::string_view owner_mod_id, std::string_view target,
                                int32_t priority, ValidatorFn fn);
    uint64_t register_object_created(std::string_view owner_mod_id, std::string_view target,
                                     int32_t priority, ObjectCreatedFn fn);
    uint64_t register_field_apply(std::string_view owner_mod_id,
                                  std::string_view target,
                                  std::string_view field_key,
                                  std::string_view consumer_stage,
                                  int32_t priority,
                                  FieldApplyFn fn);

    bool unregister(std::string_view owner_mod_id, uint64_t handle);
    void unregister_mod(std::string_view mod_id) override;

    /* Listing, Describing & Diagnostics */
    [[nodiscard]] std::vector<ParserHandlerSpec> list_handlers(std::string_view target = {}) const;
    [[nodiscard]] std::vector<ParserDecoderSpec> list_decoders(std::string_view target = {}) const;
    [[nodiscard]] std::vector<ParserGrammarSpec> list_grammars(std::string_view target = {}) const;
    [[nodiscard]] std::vector<ParserFieldSpec> list_fields(std::string_view target = {}) const;
    [[nodiscard]] std::vector<ParserTypeSpec> list_types(std::string_view target = {}) const;
    [[nodiscard]] ParserTargetDescription describe_target(std::string_view target,
                                                          const ParserRuntimeCapabilities& caps = {}) const;
    [[nodiscard]] ParserDiagnosticsSnapshot get_diagnostics(const ParserRuntimeCapabilities& caps = {}) const;
    void reset_counters_for_test();

    /* Unified Parse & Validate Entry Points */
    ParserRecordProcessResult process_source(std::string_view target,
                                             std::string_view input,
                                             const ParserSourceContext& ctx) override;
    std::vector<ParserDiagnosticItem> validate_ir(std::string_view target,
                                                  std::string_view ir_json,
                                                  const ParserSourceContext& ctx);

    /* Controlled Managed Object Lifecycle (ark.object.*) */
    uint64_t create_object(std::string_view owner_mod_id,
                           std::string_view kind,
                           std::string_view id = {},
                           std::string_view initial_fields_json = {},
                           std::string_view initial_ir_json = {},
                           std::string_view assets_json = {},
                           std::string* out_error = nullptr);
    bool get_object_field(uint64_t handle,
                          const std::vector<std::string>& path,
                          std::string& out_value_json,
                          std::string* out_error = nullptr) const;
    bool set_object_field(std::string_view caller_mod_id,
                          uint64_t handle,
                          const std::vector<std::string>& path,
                          std::string_view value_json,
                          std::string* out_error = nullptr);
    bool construct_object(std::string_view caller_mod_id,
                          uint64_t handle,
                          std::string* out_error = nullptr);
    ManagedObjectValidateResult validate_object(uint64_t handle,
                                                std::function<std::vector<ParserDiagnosticItem>(const ManagedObjectInfo&)> backend_validator = {});
    ManagedObjectPublishResult publish_object(std::string_view caller_mod_id,
                                              uint64_t handle,
                                              ObjectPublisherFn publisher,
                                              bool auto_construct = false);
    bool release_object(std::string_view caller_mod_id, uint64_t handle);
    [[nodiscard]] ManagedObjectInfo inspect_object(uint64_t handle) const;

    /* IParserExtensionPort implementation */
    [[nodiscard]] bool has_hooks_for(std::string_view target) const noexcept override;
    [[nodiscard]] bool has_field_appliers(std::string_view target,
                                          std::string_view consumer_stage) const noexcept override;
    uint64_t notify_object_published(std::string_view kind,
                                     std::string_view object_id,
                                     std::string_view fields_json,
                                     uint64_t revision,
                                     std::string_view owner_mod_id,
                                     uint64_t existing_handle = 0) override;
    void invalidate_objects(std::string_view kind, std::string_view object_id) override;
    [[nodiscard]] uint64_t active_object_handle(std::string_view kind,
                                                std::string_view object_id) const override;
    void apply_song_select_display(std::string_view song_id,
                                   int32_t difficulty,
                                   std::string_view record_json,
                                   FieldApplyDisplayState& io_state) override;
    void apply_before_launch(std::string_view song_id,
                             int32_t difficulty,
                             int32_t game_mode,
                             std::string_view record_json,
                             FieldApplyLaunchState& io_state) override;
    void apply_song_cell_update(std::string_view song_id,
                                int32_t rating_class,
                                std::string_view record_json,
                                void* cell_ptr) override;
    void apply_chart_build(std::string_view song_id,
                           int32_t difficulty,
                           std::string_view record_json,
                           std::string_view aff_headers_json,
                           FieldApplyChartState& io_state) override;
    void record_native_parse_call(std::string_view target) noexcept override;

private:
    struct HandlerEntry {
        ParserHandlerSpec spec;
        ParserHandlerFn fn;
    };
    struct DecoderEntry {
        ParserDecoderSpec spec;
        DecoderFn fn;
    };
    struct BeforeParseEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string target;
        int32_t priority = 0;
        BeforeParseFn fn;
    };
    struct AfterParseEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string target;
        int32_t priority = 0;
        AfterParseFn fn;
    };
    struct TokenizeEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string target;
        int32_t priority = 0;
        TokenizeFn fn;
    };
    struct StatementEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string target;
        int32_t priority = 0;
        StatementFn fn;
    };
    struct UnknownEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string target;
        int32_t priority = 0;
        UnknownFn fn;
    };
    struct ErrorEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string target;
        int32_t priority = 0;
        ErrorFn fn;
    };
    struct FieldEntry {
        ParserFieldSpec spec;
        FieldMigrateFn migrate_fn;
    };
    struct ValidatorEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string target;
        int32_t priority = 0;
        ValidatorFn fn;
    };
    struct ObjectCreatedEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string target;
        int32_t priority = 0;
        ObjectCreatedFn fn;
    };
    struct FieldApplyEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string target;
        std::string field_key;
        std::string consumer_stage;
        int32_t priority = 0;
        FieldApplyFn fn;
    };
    struct ActivePassFrame {
        uint64_t pass_id = 0;
        std::string target;
        ParserSourceContext ctx;
        std::string current_input;
        ParserMode active_mode = ParserMode::Observe;
        std::vector<HandlerEntry> chain;
        size_t chain_index = 0;
        std::set<size_t> called_next_slots;
        bool in_original_call = false;
        bool invoked_original = false;
        ActivePassFrame* prev = nullptr;
    };

    static thread_local ActivePassFrame* tls_active_pass_;

    void refresh_fast_flags_locked() noexcept;
    void record_failure(ParserDiagnosticItem diag);
    void dispatch_error(const ParserDiagnosticItem& diag);
    ParserRecordProcessResult run_builtin_parse(std::string_view target,
                                                std::string_view input,
                                                const ParserSourceContext& ctx,
                                                bool allow_extend_stages);
    bool normalize_and_enrich_ir(std::string_view target,
                                 const ParserSourceContext& ctx,
                                 std::string& io_ir_json,
                                 std::vector<ParserDiagnosticItem>& out_diags);
    std::string derive_text_from_ir(std::string_view target, std::string_view ir_json) const;
    std::optional<std::string> resolve_registered_field_value(
        std::string_view target,
        std::string_view field_key,
        std::string_view record_json) const;

    core::ILogger* logger_ = nullptr;
    mutable std::mutex mutex_;
    std::atomic<bool> any_hooks_{false};
    std::atomic<bool> any_field_appliers_{false};

    uint64_t next_handle_ = 1;
    uint64_t next_pass_id_ = 1;
    uint64_t next_diag_seq_ = 1;
    uint64_t next_object_handle_ = 1;

    std::unordered_map<std::string, uint64_t> native_parse_calls_;
    std::unordered_map<std::string, uint64_t> replace_bypass_calls_;

    std::vector<HandlerEntry> handlers_;
    std::vector<DecoderEntry> decoders_;
    std::vector<ParserGrammarSpec> grammars_;
    std::vector<BeforeParseEntry> before_parse_;
    std::vector<AfterParseEntry> after_parse_;
    std::vector<TokenizeEntry> tokenizers_;
    std::vector<StatementEntry> statements_;
    std::vector<UnknownEntry> unknowns_;
    std::vector<ErrorEntry> errors_;
    std::vector<FieldEntry> fields_;
    std::vector<ParserTypeSpec> types_;
    std::vector<ValidatorEntry> validators_;
    std::vector<ObjectCreatedEntry> object_created_;
    std::vector<FieldApplyEntry> field_appliers_;

    std::vector<ParserConflictRecord> conflicts_;
    std::deque<ParserDiagnosticItem> failures_;

    std::unordered_map<uint64_t, ManagedObjectInfo> objects_;
    std::map<std::pair<std::string, std::string>, uint64_t> active_published_handles_;
    std::map<std::pair<std::string, std::string>, uint64_t> object_generations_;
};

} // namespace ark::runtime
