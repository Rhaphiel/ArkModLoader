#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ark_api.h"

namespace ark::core {

struct SemVer {
    uint32_t major = 0;
    uint32_t minor = 0;
    uint32_t patch = 0;

    [[nodiscard]] static std::optional<SemVer> parse(std::string_view text);
    [[nodiscard]] int compare(const SemVer& other) const noexcept;
    [[nodiscard]] std::string to_string() const;

    bool operator==(const SemVer& o) const noexcept { return compare(o) == 0; }
    bool operator!=(const SemVer& o) const noexcept { return compare(o) != 0; }
    bool operator<(const SemVer& o) const noexcept { return compare(o) < 0; }
    bool operator<=(const SemVer& o) const noexcept { return compare(o) <= 0; }
    bool operator>(const SemVer& o) const noexcept { return compare(o) > 0; }
    bool operator>=(const SemVer& o) const noexcept { return compare(o) >= 0; }
};

/**
 * SemVer version-range constraint evaluator (Manifest v2 `loader_api`).
 *
 * Supports space/comma-separated AND clauses of:
 *   `*`, `0.5.0`, `=0.5.0`, `==0.5.0`, `>=0.5.0`, `>0.4.0`, `<=1.0.0`, `<1.0.0`,
 *   `^0.5.0` (SemVer caret), `~0.5.0` (SemVer tilde), plus 2-part shorthand (`0.5`).
 */
struct SemVerRange {
    enum class Op : uint8_t { Any, Eq, Gt, Ge, Lt, Le };

    struct Clause {
        Op op = Op::Any;
        SemVer version{};
    };

    std::string raw;
    std::vector<Clause> clauses;

    [[nodiscard]] static std::optional<SemVerRange> parse(std::string_view expr);
    [[nodiscard]] bool matches(const SemVer& v) const noexcept;
    /* True if the constraint explicitly targets pre-1.0 (0.x) loader APIs (ADR-003). */
    [[nodiscard]] bool targets_pre_1_0() const noexcept;
};

struct ModDependency {
    std::string id;
    SemVer min_version{};
};

struct ModIncompatibility {
    std::string id;
    std::string version_expr = "*";
    std::optional<SemVerRange> version_range;
    std::string reason;

    [[nodiscard]] bool matches_version(const SemVer& v) const noexcept {
        return !version_range.has_value() || version_range->matches(v);
    }
};

enum class DeclarativeSettingType : uint8_t {
    Bool = 0,
    Int = 1,
    Float = 2,
    String = 3,
    Enum = 4,
    File = 5,
    Header = 6,
};

struct DeclarativeSettingSpec {
    std::string key;
    DeclarativeSettingType type = DeclarativeSettingType::Bool;
    std::string title;
    std::string description;
    std::string category = "general";
    std::string submenu_id;
    std::string hint;
    std::string file_mime = "*/*";
    std::vector<std::string> options;
    bool default_bool = false;
    int64_t default_int = 0;
    double default_float = 0.0;
    std::string default_string;
    int32_t default_option = 0;
    double min_value = 0.0;
    double max_value = 1.0;
    double step = 0.0;
    bool has_min = false;
    bool has_max = false;
    bool requires_restart = false;
    int32_t order = 100;
};

/**
 * Declared & effective Mod classification for fine-grained sandbox isolation.
 *  - Hack : 作弊 (HACK) — always forced into offline sandbox on both official and community servers.
 *  - Fun  : 功能 (FUN)  — honors declared sandbox toggle; warns on official server.
 *  - Fix  : 修复 (FIX)  — honors declared sandbox toggle; warns on official server.
 *  - Help : 辅助 (HELP) — honors declared sandbox toggle; warns on official server.
 *  - Vis  : 视觉 (VIS)  — honors declared sandbox toggle; no risk warning on official or community server.
 *  - Edit : 修改 (EDIT) — runtime/high-risk display override for judgement or upload-packet edits;
 *                         forces offline sandbox on official server, honors toggle with risk warning on community.
 */
enum class ModCategory : uint8_t {
    Unspecified = 0,
    Hack = 1,
    Fun = 2,
    Fix = 3,
    Help = 4,
    Vis = 5,
    Edit = 6,
};

struct ModSandboxPolicyResult {
    ModCategory declared_type = ModCategory::Vis;
    ModCategory display_type = ModCategory::Vis;
    bool sandbox_declared = false;
    bool sandbox_enforced = false;
    bool risk_warning = false;
    bool high_risk_edit = false;
    std::string risk_reason;
};

struct ModManifest {
    static constexpr uint32_t kHighRiskCapabilities =
        ARK_CAP_NATIVE_HOOK |
        ARK_CAP_NET_ROUTE |
        ARK_CAP_COMMUNITY_SERVER |
        ARK_CAP_FILE_IMPORT |
        ARK_CAP_TIMELINE_CONTROL |
        ARK_CAP_LOCAL_IPC |
        ARK_CAP_ENGINE_REFLECT;

    std::string id;
    std::string name;
    SemVer version{};
    uint32_t capabilities = ARK_CAP_NONE;
    int32_t priority = 0;
    bool default_enabled = true; /* Declared mod.json `enabled` default before user toggle overrides */
    std::string mod_directory;  /* Root discovered alongside mod.json */
    std::string source_sha256;  /* Digest of the exact JSON used to construct this manifest. */
    std::string wasm_entry;     /* Optional mod-relative WebAssembly binary */
    uint32_t wasm_memory_limit_mib = 16;
    uint32_t lua_memory_limit_mib = 16;
    std::string entry_script;   /* Optional Lua (or legacy native) entrypoint inside mod folder */
    std::string native_entry;   /* Optional native .so/.dll/.dylib entrypoint (enables hybrid native+Lua mods) */
    std::string asset_root;     /* Optional VFS overlay subfolder */
    std::vector<ModDependency> dependencies;
    std::vector<ModIncompatibility> incompatibilities;
    std::vector<DeclarativeSettingSpec> settings;
    uint32_t manifest_version = 1; /* 1 = legacy, 2 = loader_api + permissions, 3 = extension depends/bindings/caps/abi_min */
    std::string loader_api;
    std::optional<SemVerRange> loader_api_range;
    std::vector<std::string> permissions; /* Canonical legacy permission names from v2/v3 `permissions` / `capabilities` */
    std::vector<std::string> capability_ids; /* ADR-004 extensible canonical capability IDs (`ark.cap.*` + namespaced) */
    bool experimental_apis = false; /* (ADR-003): explicit opt-in for experimental Lua APIs on v1.x */
    ModCategory mod_type = ModCategory::Unspecified; /* Declared mod.json `type`: HACK/FUN/FIX/HELP/VIS */
    std::optional<bool> declared_sandbox;            /* Declared mod.json `sandbox`: true/false ("offline"/"standard") */
    bool high_risk_edit_declared = false;            /* Static high-risk judgement/packet edit marker */

    /* Manifest v3 native extension metadata (single source for first-party & third-party extensions) */
    std::string abi_min;                        /* Minimum C-ABI version string, e.g. "2.0" */
    std::optional<uint32_t> abi_min_packed;     /* Packed (major << 16) | minor */
    std::vector<std::string> required_binding_keys; /* symbol:/vtable_slot:/struct_offset:/data_rva:/rtti: */
    std::vector<std::string> provided_capabilities; /* Host capability tags contributed when active */
    std::string extension_group;                /* Optional bundled group selector ("presentation" | "play" | "ops") */
    bool safe_mode_required = false;             /* First-party bootstrap extension required during CrashGuard Safe Mode */

    [[nodiscard]] static bool is_native_binary_path(std::string_view path) noexcept {
        return path.ends_with(".so") || path.ends_with(".dll") || path.ends_with(".dylib");
    }

    [[nodiscard]] bool is_native_entry() const noexcept {
        return !native_entry.empty() || is_native_binary_path(entry_script);
    }

    [[nodiscard]] bool has_lua_entry() const noexcept {
        return !entry_script.empty() && !is_native_binary_path(entry_script);
    }

    [[nodiscard]] bool is_hybrid_mod() const noexcept {
        return !native_entry.empty() && has_lua_entry();
    }

    [[nodiscard]] std::string effective_native_entry() const {
        if (!native_entry.empty()) return native_entry;
        if (is_native_binary_path(entry_script)) return entry_script;
        return {};
    }

    [[nodiscard]] static std::optional<uint32_t> parse_abi_version(std::string_view text) noexcept;
    [[nodiscard]] static std::optional<ModCategory> parse_mod_category(std::string_view text) noexcept;
    [[nodiscard]] static std::string_view mod_category_code(ModCategory cat) noexcept;
    [[nodiscard]] static std::string_view mod_category_label(ModCategory cat) noexcept;

    [[nodiscard]] static constexpr bool is_abi_compatible(uint32_t required_packed,
                                                          uint32_t provided_packed) noexcept {
        return required_packed != 0 &&
               (required_packed >> 16) == (provided_packed >> 16) &&
               required_packed <= provided_packed;
    }

    [[nodiscard]] static constexpr bool is_valid_binding_key(std::string_view key) noexcept {
        const auto check = [](std::string_view k, std::string_view prefix) noexcept {
            return k.size() > prefix.size() && k.starts_with(prefix);
        };
        return check(key, "symbol:") || check(key, "code_patch:") ||
               check(key, "vtable_slot:") || check(key, "struct_offset:") ||
               check(key, "data_rva:") || check(key, "rtti:");
    }

    [[nodiscard]] bool allows_experimental_apis() const noexcept {
        if (manifest_version < 2) return true;
        if (experimental_apis) return true;
        return loader_api_range.has_value() && loader_api_range->targets_pre_1_0();
    }

    [[nodiscard]] ModCategory effective_declared_category() const noexcept;
    [[nodiscard]] bool effective_declared_sandbox() const noexcept;
    [[nodiscard]] ModSandboxPolicyResult evaluate_sandbox_policy(
        bool server_is_official = true,
        bool runtime_high_risk_edit = false,
        std::string_view edit_reason = {}) const;

    [[nodiscard]] bool requires_offline_sandbox(bool server_is_official = true,
                                                bool runtime_high_risk_edit = false) const noexcept {
        const ModCategory declared = effective_declared_category();
        const bool high_risk = runtime_high_risk_edit || high_risk_edit_declared;
        if (declared == ModCategory::Hack) return true;
        if (high_risk && server_is_official) return true;
        return effective_declared_sandbox();
    }

    [[nodiscard]] uint32_t high_risk_capabilities() const noexcept {
        return capabilities & kHighRiskCapabilities;
    }

    [[nodiscard]] bool requires_user_consent() const noexcept {
        return manifest_version >= 2 && high_risk_capabilities() != ARK_CAP_NONE;
    }

    /* Lua & Loader API SemVer series (ADR-003): decoupled from native C-ABI major bumps (ADR-005). */
    [[nodiscard]] static constexpr SemVer current_loader_api_version() noexcept {
        return SemVer{1, 2, 0};
    }

    /* Packed native C-ABI version (ADR-005). */
    [[nodiscard]] static constexpr uint32_t current_c_abi_version() noexcept {
        return ARK_API_VERSION_PACKED;
    }

    [[nodiscard]] static uint32_t parse_capability_name(std::string_view name) noexcept;
    [[nodiscard]] static std::vector<std::string> capability_names(uint32_t mask);

    /* ADR-004 extensible string capability IDs + 32-bit compatibility projection */
    [[nodiscard]] static std::string_view capability_id_for_flag(uint32_t single_flag) noexcept;
    [[nodiscard]] static uint32_t parse_capability_id_to_flag(std::string_view name_or_id) noexcept;
    [[nodiscard]] static bool is_valid_capability_id(std::string_view id) noexcept;
    [[nodiscard]] static std::string normalize_capability_id(std::string_view name_or_id);
    [[nodiscard]] static std::vector<std::string> capability_ids_from_mask(uint32_t mask);
    [[nodiscard]] static bool is_high_risk_capability_id(std::string_view name_or_id) noexcept;
    [[nodiscard]] static bool is_offline_sandbox_capability_id(std::string_view name_or_id) noexcept;

    [[nodiscard]] bool has_capability_id(std::string_view name_or_id) const noexcept;
    [[nodiscard]] std::vector<std::string> effective_capability_ids() const;
};

struct LoadPlan {
    std::vector<ModManifest> ordered_mods;
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
    bool offline_sandbox_required = false;

    [[nodiscard]] bool ok() const noexcept { return errors.empty(); }
};

struct ProvidedDependency {
    std::string id;
    SemVer version{};
    bool active = true;
    std::string unavailable_reason; /* Populated when active == false */
};

struct RejectedMod {
    std::string id;
    std::string reason;
};

struct PartialLoadPlan {
    std::vector<ModManifest> ordered_mods;
    std::vector<RejectedMod> rejected_mods;
    std::vector<std::string> warnings;
    bool offline_sandbox_required = false;
};

/**
 * Validates mod manifests, verifies `loader_api` compatibility and dependency version ranges,
 * detects dependency cycles, produces a deterministic topological load order, and computes
 * Offline Sandbox state.
 */
class ModResolver {
public:
    [[nodiscard]] static LoadPlan resolve(
        const std::vector<ModManifest>& manifests,
        SemVer loader_api_version = ModManifest::current_loader_api_version(),
        uint32_t provided_abi = ModManifest::current_c_abi_version(),
        bool server_is_official = true);

    /* Isolates per-mod compatibility, missing/version-mismatched/inactive dependency, and cycle
     * failures so unrelated valid mods continue loading in deterministic topological order. */
    [[nodiscard]] static PartialLoadPlan resolve_partial(
        const std::vector<ModManifest>& manifests,
        const std::vector<ProvidedDependency>& provided_deps = {},
        SemVer loader_api_version = ModManifest::current_loader_api_version(),
        uint32_t provided_abi = ModManifest::current_c_abi_version(),
        bool server_is_official = true);
};

} // namespace ark::core
