#include "mod_discovery/mod_scanner.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "data/json.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "data/zip_archive.hpp"
#include "wasm_host/wasm_host_port.hpp"

namespace ark::runtime {

namespace {

bool is_confined_relative_path(std::string_view rel, bool allow_dot_root) noexcept {
    if (rel.empty() || rel.size() > 512u) return false;
    if (rel.find('\0') != std::string_view::npos) return false;
    if (rel.front() == '/' || rel.front() == '\\') return false;
    if (rel.find(':') != std::string_view::npos) return false;
    if (allow_dot_root && (rel == "." || rel == "./")) return true;
    size_t pos = 0;
    bool has_non_dot_segment = false;
    while (pos <= rel.size()) {
        const size_t sep = rel.find_first_of("/\\", pos);
        const std::string_view seg = (sep == std::string_view::npos)
                                         ? rel.substr(pos)
                                         : rel.substr(pos, sep - pos);
        if (seg == "..") return false;
        if (!seg.empty() && seg != ".") {
            has_non_dot_segment = true;
        }
        if (sep == std::string_view::npos) break;
        pos = sep + 1u;
    }
    return has_non_dot_segment || allow_dot_root;
}

std::string normalize_rel_slashes(std::string_view rel) {
    std::string out(rel);
    std::replace(out.begin(), out.end(), '\\', '/');
    while (out.size() > 2u && out[0] == '.' && out[1] == '/') {
        out.erase(0, 2u);
    }
    while (out.size() > 1u && out.back() == '/') {
        out.pop_back();
    }
    return out;
}

bool is_path_within_root(const std::filesystem::path& candidate,
                         const std::filesystem::path& root,
                         bool allow_equal) noexcept {
    auto cit = candidate.begin();
    auto rit = root.begin();
    for (; rit != root.end(); ++rit, ++cit) {
        if (cit == candidate.end() || *cit != *rit) return false;
    }
    return allow_equal ? true : (cit != candidate.end());
}

std::optional<std::string> resolve_confined_mod_path(std::string_view mod_dir,
                                                     std::string_view rel,
                                                     bool allow_dot_root,
                                                     std::string_view field_name,
                                                     std::string* out_error) {
    if (!is_confined_relative_path(rel, allow_dot_root)) {
        if (out_error) {
            *out_error = "Field '" + std::string(field_name) + "' must be a relative path confined to the mod directory";
        }
        return std::nullopt;
    }
    const std::string clean_rel = normalize_rel_slashes(rel);
    if (mod_dir.empty()) {
        return clean_rel;
    }
    std::string joined(mod_dir);
    while (!joined.empty() && (joined.back() == '/' || joined.back() == '\\')) joined.pop_back();
    if (clean_rel != ".") {
        joined.push_back('/');
        joined.append(clean_rel);
    }

    // If mod_dir exists on disk, also reject symlinks escaping mod_dir.
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root_p = core::path_from_utf8(mod_dir);
    if (fs::exists(root_p, ec) && !ec) {
        const fs::path canon_root = fs::weakly_canonical(root_p, ec);
        if (!ec) {
            const fs::path canon_target = fs::weakly_canonical(core::path_from_utf8(joined), ec);
            if (ec || !is_path_within_root(canon_target, canon_root, allow_dot_root)) {
                if (out_error) {
                    *out_error = "Field '" + std::string(field_name) + "' escapes the mod directory";
                }
                return std::nullopt;
            }
        }
    }
    return joined;
}

std::string join_path(std::string_view base, std::string_view rel) {
    if (rel.empty()) return std::string(base);
    if (base.empty()) return std::string(rel);
    std::string out(base);
    while (!out.empty() && (out.back() == '/' || out.back() == '\\')) out.pop_back();
    out.push_back('/');
    out.append(rel);
    return out;
}

bool is_snake_capability_tag(std::string_view s) noexcept {
    if (s.empty()) return false;
    const unsigned char first = static_cast<unsigned char>(s.front());
    if (!(first >= 'a' && first <= 'z')) return false;
    for (unsigned char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

} // namespace

std::optional<DiscoveredMod> ModScanner::parse_manifest_json(
    std::string_view json_text,
    std::string_view mod_dir,
    std::string* out_error) {
    json::JsonVal root;
    std::string err;
    if (!json::MiniJsonParser(json_text).parse(root, &err) || !root.is_obj()) {
        if (out_error) *out_error = err.empty() ? "Root JSON must be an object" : err;
        return std::nullopt;
    }

    const auto* id_val = root.find("id");
    if (!id_val || !id_val->is_str() || id_val->as_str().empty()) {
        if (out_error) *out_error = "Missing required string field 'id'";
        return std::nullopt;
    }

    DiscoveredMod mod;
    mod.mod_dir = std::string(mod_dir);
    mod.manifest.mod_directory = mod.mod_dir;
    mod.manifest.source_sha256 = core::crypto::sha256_hex(json_text.data(), json_text.size());
    mod.manifest.id = id_val->as_str();

    if (const auto* name_val = root.find("name"); name_val && name_val->is_str()) {
        mod.manifest.name = name_val->as_str();
    } else {
        mod.manifest.name = mod.manifest.id;
    }

    if (const auto* ver_val = root.find("version"); ver_val && ver_val->is_str()) {
        auto parsed_v = core::SemVer::parse(ver_val->as_str());
        if (!parsed_v) {
            if (out_error) *out_error = "Invalid semver string in 'version'";
            return std::nullopt;
        }
        mod.manifest.version = *parsed_v;
    } else {
        mod.manifest.version = {0, 1, 0};
    }

    if (const auto* en_val = root.find("enabled"); en_val && en_val->is_bool()) {
        mod.enabled = en_val->as_bool();
        mod.manifest.default_enabled = mod.enabled;
    }

    if (const auto* pri_val = root.find("priority"); pri_val && pri_val->is_int()) {
        mod.manifest.priority = static_cast<int32_t>(pri_val->as_int());
    }

    const auto* script = root.find("entry_script");
    if (!script) {
        script = root.find("entry"); // Older example manifests used this name.
    }
    if (script) {
        if (!script->is_str()) {
            if (out_error) *out_error = "Field 'entry_script' must be a string";
            return std::nullopt;
        }
        if (!script->as_str().empty()) {
            auto confined = resolve_confined_mod_path(mod_dir, script->as_str(), false, "entry_script", out_error);
            if (!confined) return std::nullopt;
            mod.manifest.entry_script = std::move(*confined);
        }
    }
    if (const auto* limit = root.find("lua_memory_limit_mb")) {
        if (!mod.manifest.has_lua_entry() || !limit->is_int() ||
            (limit->as_int() != 16 && limit->as_int() != 32)) {
            if (out_error) *out_error = "'lua_memory_limit_mb' requires a Lua entry and a value of 16 or 32";
            return std::nullopt;
        }
        mod.manifest.lua_memory_limit_mib = static_cast<uint32_t>(limit->as_int());
    }

    if (const auto* wasm = root.find("wasm_entry")) {
        if (!wasm->is_str() || wasm->as_str().size() > 512 || !wasm->as_str().ends_with(".wasm") ||
            !SecureZipExtractor::is_safe_relative_entry_path(wasm->as_str())) {
            if (out_error) *out_error = "Field 'wasm_entry' must be a mod-relative .wasm path";
            return std::nullopt;
        }
        mod.manifest.wasm_entry = wasm->as_str();
    }
    if (const auto* limit = root.find("wasm_memory_limit_mb")) {
        if (mod.manifest.wasm_entry.empty() || !limit->is_int() || limit->as_int() < 1 ||
            limit->as_int() > IWasmHostPort::kMaxMemoryMiB) {
            if (out_error) *out_error = "'wasm_memory_limit_mb' requires wasm_entry and a value from 1 to 64";
            return std::nullopt;
        }
        mod.manifest.wasm_memory_limit_mib = static_cast<uint32_t>(limit->as_int());
    }

    if (const auto* nat_val = root.find("native_entry")) {
        if (!nat_val->is_str() || nat_val->as_str().empty() ||
            !core::ModManifest::is_native_binary_path(nat_val->as_str())) {
            if (out_error) *out_error = "Field 'native_entry' must be a non-empty .so/.dll/.dylib path";
            return std::nullopt;
        }
        auto confined = resolve_confined_mod_path(mod_dir, nat_val->as_str(), false, "native_entry", out_error);
        if (!confined) return std::nullopt;
        mod.manifest.native_entry = std::move(*confined);
    }

    if (!mod.manifest.wasm_entry.empty() && mod.manifest.is_native_entry()) {
        if (out_error) *out_error = "wasm_entry and a native binary entry are mutually exclusive";
        return std::nullopt;
    }

    const auto* type_val = root.find("type");
    if (!type_val) type_val = root.find("mod_type");
    if (type_val) {
        if (!type_val->is_str()) {
            if (out_error) *out_error = "Field 'type' must be a string (HACK/FUN/FIX/HELP/VIS)";
            return std::nullopt;
        }
        const auto parsed_cat = core::ModManifest::parse_mod_category(type_val->as_str());
        if (!parsed_cat) {
            if (out_error) {
                *out_error = "Invalid mod 'type': '" + type_val->as_str() + "' (expected HACK/FUN/FIX/HELP/VIS)";
            }
            return std::nullopt;
        }
        mod.manifest.mod_type = *parsed_cat;
    }

    if (const auto* sb_val = root.find("sandbox")) {
        if (sb_val->is_bool()) {
            mod.manifest.declared_sandbox = sb_val->as_bool();
        } else if (sb_val->is_str()) {
            std::string lower = sb_val->as_str();
            std::transform(lower.begin(), lower.end(), lower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower == "offline" || lower == "on" || lower == "true") {
                mod.manifest.declared_sandbox = true;
            } else if (lower == "standard" || lower == "off" || lower == "false") {
                mod.manifest.declared_sandbox = false;
            } else {
                if (out_error) {
                    *out_error = "Invalid 'sandbox' value: '" + sb_val->as_str() +
                                 "' (expected boolean or 'offline'/'standard')";
                }
                return std::nullopt;
            }
        } else {
            if (out_error) *out_error = "Field 'sandbox' must be a boolean or 'offline'/'standard'";
            return std::nullopt;
        }
    }

    if (const auto* asset_val = root.find("asset_root")) {
        if (!asset_val->is_str()) {
            if (out_error) *out_error = "Field 'asset_root' must be a string";
            return std::nullopt;
        }
        if (!asset_val->as_str().empty()) {
            auto confined = resolve_confined_mod_path(mod_dir, asset_val->as_str(), true, "asset_root", out_error);
            if (!confined) return std::nullopt;
            mod.manifest.asset_root = std::move(*confined);
        }
    } else if (!mod_dir.empty()) {
        // Default convention: <mod_dir>/assets
        mod.manifest.asset_root = join_path(mod_dir, "assets");
    }

    if (const auto* mv_val = root.find("manifest_version")) {
        if (!mv_val->is_int() || (mv_val->as_int() != 1 && mv_val->as_int() != 2 && mv_val->as_int() != 3)) {
            if (out_error) *out_error = "Unsupported 'manifest_version' (expected 1, 2, or 3)";
            return std::nullopt;
        }
        mod.manifest.manifest_version = static_cast<uint32_t>(mv_val->as_int());
    }

    if (const auto* la_val = root.find("loader_api")) {
        if (!la_val->is_str() || la_val->as_str().empty()) {
            if (out_error) *out_error = "Field 'loader_api' must be a non-empty SemVer range string";
            return std::nullopt;
        }
        const std::string la_str = la_val->as_str();
        auto range = core::SemVerRange::parse(la_str);
        if (!range) {
            if (out_error) *out_error = "Invalid SemVer range in 'loader_api': " + la_str;
            return std::nullopt;
        }
        mod.manifest.loader_api = la_str;
        mod.manifest.loader_api_range = std::move(*range);
    }

    auto parse_cap_array = [&](const char* field_name, bool strict_unknown, bool allow_extensible_ids) -> bool {
        const auto* arr_val = root.find(field_name);
        if (!arr_val) return true;
        if (!arr_val->is_arr()) {
            if (out_error) *out_error = std::string("Field '") + field_name + "' must be an array";
            return false;
        }
        for (const auto& elem : *arr_val->as_arr()) {
            if (!elem.is_str()) {
                if (strict_unknown) {
                    if (out_error) *out_error = std::string("Non-string entry in '") + field_name + "'";
                    return false;
                }
                continue;
            }
            const std::string name = elem.as_str();
            const uint32_t flag = core::ModManifest::parse_capability_id_to_flag(name);
            if (flag != ARK_CAP_NONE) {
                mod.manifest.capabilities |= flag;
                const std::string_view cid = core::ModManifest::capability_id_for_flag(flag);
                if (!cid.empty()) mod.manifest.capability_ids.emplace_back(cid);
                continue;
            }
            if (allow_extensible_ids && core::ModManifest::is_valid_capability_id(name)) {
                mod.manifest.capability_ids.push_back(name);
                continue;
            }
            if (strict_unknown) {
                if (out_error) {
                    *out_error = "Unknown permission '" + name + "' in Manifest v" +
                                 std::to_string(mod.manifest.manifest_version);
                }
                return false;
            }
        }
        return true;
    };

    const bool strict_v2 = mod.manifest.manifest_version >= 2;
    const bool allow_ext_in_perms = mod.manifest.manifest_version >= 3;
    if (!parse_cap_array("capabilities", strict_v2, allow_ext_in_perms)) return std::nullopt;
    if (!parse_cap_array("permissions", strict_v2, allow_ext_in_perms)) return std::nullopt;
    if (!parse_cap_array("capability_ids", true, true)) return std::nullopt;
    mod.manifest.permissions = core::ModManifest::capability_names(mod.manifest.capabilities);
    mod.manifest.capability_ids = mod.manifest.effective_capability_ids();

    if (const auto* exp_val = root.find("experimental_apis")) {
        if (!exp_val->is_bool()) {
            if (strict_v2) {
                if (out_error) *out_error = "Field 'experimental_apis' must be a boolean in Manifest v2";
                return std::nullopt;
            }
        } else {
            mod.manifest.experimental_apis = exp_val->as_bool();
        }
    }

    auto add_dependency = [&](std::string dep_id, core::SemVer min_ver) {
        if (dep_id.empty()) return;
        for (auto& existing : mod.manifest.dependencies) {
            if (existing.id == dep_id) {
                if (min_ver > existing.min_version) existing.min_version = min_ver;
                return;
            }
        }
        mod.manifest.dependencies.push_back(core::ModDependency{std::move(dep_id), min_ver});
    };

    if (const auto* deps_val = root.find("dependencies")) {
        if (deps_val->is_obj()) {
            for (const auto& [dep_id, dep_val] : *deps_val->as_obj()) {
                core::SemVer min_ver{0, 0, 0};
                if (dep_val.is_str()) {
                    if (auto sv = core::SemVer::parse(dep_val.as_str())) {
                        min_ver = *sv;
                    }
                }
                add_dependency(dep_id, min_ver);
            }
        } else if (strict_v2) {
            if (out_error) *out_error = "Field 'dependencies' must be an object";
            return std::nullopt;
        }
    }

    // Manifest v3: `depends` (array of mod IDs or {id: min_version} map)
    if (const auto* v3_deps = root.find("depends")) {
        if (v3_deps->is_arr()) {
            for (const auto& elem : *v3_deps->as_arr()) {
                if (!elem.is_str() || elem.as_str().empty()) {
                    if (out_error) *out_error = "Field 'depends' array entries must be non-empty strings";
                    return std::nullopt;
                }
                if (elem.as_str() == mod.manifest.id) {
                    if (out_error) *out_error = "Manifest cannot list itself in 'depends'";
                    return std::nullopt;
                }
                add_dependency(elem.as_str(), core::SemVer{0, 0, 0});
            }
        } else if (v3_deps->is_obj()) {
            for (const auto& [dep_id, dep_val] : *v3_deps->as_obj()) {
                if (dep_id.empty() || dep_id == mod.manifest.id) {
                    if (out_error) *out_error = "Invalid dependency id in 'depends'";
                    return std::nullopt;
                }
                core::SemVer min_ver{0, 0, 0};
                if (dep_val.is_str() && !dep_val.as_str().empty()) {
                    auto sv = core::SemVer::parse(dep_val.as_str());
                    if (!sv) {
                        if (out_error) *out_error = "Invalid SemVer in 'depends." + dep_id + "'";
                        return std::nullopt;
                    }
                    min_ver = *sv;
                }
                add_dependency(dep_id, min_ver);
            }
        } else {
            if (out_error) *out_error = "Field 'depends' must be an array or object";
            return std::nullopt;
        }
    }

    // Manifest v3: `abi_min` (e.g. "1.2" or "1.2.0")
    if (const auto* abi_val = root.find("abi_min")) {
        if (!abi_val->is_str() || abi_val->as_str().empty()) {
            if (out_error) *out_error = "Field 'abi_min' must be a non-empty version string";
            return std::nullopt;
        }
        const auto packed = core::ModManifest::parse_abi_version(abi_val->as_str());
        if (!packed) {
            if (out_error) *out_error = "Invalid C-ABI version in 'abi_min': " + abi_val->as_str();
            return std::nullopt;
        }
        mod.manifest.abi_min = abi_val->as_str();
        mod.manifest.abi_min_packed = *packed;
    }

    // Manifest v3: `required_binding_keys` (symbol:/vtable_slot:/struct_offset:/data_rva:/rtti:)
    if (const auto* bkeys_val = root.find("required_binding_keys")) {
        if (!bkeys_val->is_arr()) {
            if (out_error) *out_error = "Field 'required_binding_keys' must be an array";
            return std::nullopt;
        }
        for (const auto& elem : *bkeys_val->as_arr()) {
            if (!elem.is_str() || !core::ModManifest::is_valid_binding_key(elem.as_str())) {
                if (out_error) {
                    *out_error = "Invalid entry in 'required_binding_keys' (expected symbol:/vtable_slot:/struct_offset:/data_rva:/rtti:)";
                }
                return std::nullopt;
            }
            if (std::ranges::find(mod.manifest.required_binding_keys, elem.as_str()) ==
                mod.manifest.required_binding_keys.end()) {
                mod.manifest.required_binding_keys.push_back(elem.as_str());
            }
        }
    }

    // Manifest v3: `provided_capabilities` (snake_case host capability tags)
    if (const auto* pcaps_val = root.find("provided_capabilities")) {
        if (!pcaps_val->is_arr()) {
            if (out_error) *out_error = "Field 'provided_capabilities' must be an array";
            return std::nullopt;
        }
        for (const auto& elem : *pcaps_val->as_arr()) {
            if (!elem.is_str() || !is_snake_capability_tag(elem.as_str())) {
                if (out_error) *out_error = "Invalid capability tag in 'provided_capabilities' (expected snake_case)";
                return std::nullopt;
            }
            if (std::ranges::find(mod.manifest.provided_capabilities, elem.as_str()) ==
                mod.manifest.provided_capabilities.end()) {
                mod.manifest.provided_capabilities.push_back(elem.as_str());
            }
        }
    }

    // Manifest v3 optional bundled extension group ("presentation" | "play" | "ops")
    if (const auto* grp_val = root.find("extension_group")) {
        if (!grp_val->is_str() ||
            (grp_val->as_str() != "presentation" && grp_val->as_str() != "play" && grp_val->as_str() != "ops")) {
            if (out_error) *out_error = "Field 'extension_group' must be 'presentation', 'play', or 'ops'";
            return std::nullopt;
        }
        mod.manifest.extension_group = grp_val->as_str();
    }

    if (const auto* safe_mode_val = root.find("safe_mode_required")) {
        if (!safe_mode_val->is_bool()) {
            if (out_error) *out_error = "Field 'safe_mode_required' must be a boolean";
            return std::nullopt;
        }
        mod.manifest.safe_mode_required = safe_mode_val->as_bool();
    }

    // Optional `incompatibilities`: object {mod_id: semver_range | {version, reason}} or array [mod_id | {id, version, reason}]
    if (const auto* inc_val = root.find("incompatibilities")) {
        auto add_incompat = [&](std::string target_id, std::string ver_expr, std::string reason) -> bool {
            if (target_id.empty() || target_id == mod.manifest.id) {
                if (out_error) *out_error = "Invalid mod id in 'incompatibilities'";
                return false;
            }
            if (ver_expr.empty()) ver_expr = "*";
            auto parsed_r = core::SemVerRange::parse(ver_expr);
            if (!parsed_r) {
                if (out_error) *out_error = "Invalid SemVer range in 'incompatibilities." + target_id + "': " + ver_expr;
                return false;
            }
            for (auto& existing : mod.manifest.incompatibilities) {
                if (existing.id == target_id) {
                    existing.version_expr = std::move(ver_expr);
                    existing.version_range = std::move(*parsed_r);
                    existing.reason = std::move(reason);
                    return true;
                }
            }
            mod.manifest.incompatibilities.push_back(core::ModIncompatibility{
                std::move(target_id), std::move(ver_expr), std::move(*parsed_r), std::move(reason)});
            return true;
        };

        if (inc_val->is_obj()) {
            for (const auto& [target_id, entry] : *inc_val->as_obj()) {
                if (entry.is_str()) {
                    if (!add_incompat(target_id, entry.as_str(), {})) return std::nullopt;
                } else if (entry.is_obj()) {
                    std::string ver = "*";
                    std::string reason;
                    if (const auto* v = entry.find("version")) {
                        if (!v->is_str()) {
                            if (out_error) *out_error = "Field 'incompatibilities." + target_id + ".version' must be a string";
                            return std::nullopt;
                        }
                        ver = v->as_str();
                    }
                    if (const auto* r = entry.find("reason"); r && r->is_str()) {
                        reason = r->as_str();
                    }
                    if (!add_incompat(target_id, std::move(ver), std::move(reason))) return std::nullopt;
                } else {
                    if (out_error) *out_error = "Entry 'incompatibilities." + target_id + "' must be a string or object";
                    return std::nullopt;
                }
            }
        } else if (inc_val->is_arr()) {
            for (const auto& elem : *inc_val->as_arr()) {
                if (elem.is_str()) {
                    if (!add_incompat(elem.as_str(), "*", {})) return std::nullopt;
                } else if (elem.is_obj()) {
                    const auto* id_f = elem.find("id");
                    if (!id_f || !id_f->is_str() || id_f->as_str().empty()) {
                        if (out_error) *out_error = "Object entry in 'incompatibilities' requires string 'id'";
                        return std::nullopt;
                    }
                    std::string ver = "*";
                    std::string reason;
                    if (const auto* v = elem.find("version")) {
                        if (!v->is_str()) {
                            if (out_error) *out_error = "Field 'incompatibilities[].version' must be a string";
                            return std::nullopt;
                        }
                        ver = v->as_str();
                    }
                    if (const auto* r = elem.find("reason"); r && r->is_str()) {
                        reason = r->as_str();
                    }
                    if (!add_incompat(id_f->as_str(), std::move(ver), std::move(reason))) return std::nullopt;
                } else {
                    if (out_error) *out_error = "Array entry in 'incompatibilities' must be a string or object";
                    return std::nullopt;
                }
            }
        } else {
            if (out_error) *out_error = "Field 'incompatibilities' must be an object or array";
            return std::nullopt;
        }
    }

    // Optional declarative `settings` schema (SettingV3-style): parsed at scan time for zero-code config UI
    if (const auto* settings_val = root.find("settings")) {
        if (!settings_val->is_obj()) {
            if (out_error) *out_error = "Field 'settings' must be an object";
            return std::nullopt;
        }
        int32_t seq_order = 10;
        for (const auto& [skey, sval] : *settings_val->as_obj()) {
            if (skey.empty() || !sval.is_obj()) {
                if (out_error) *out_error = "Each entry in 'settings' must be a keyed object";
                return std::nullopt;
            }
            const auto* type_f = sval.find("type");
            if (!type_f || !type_f->is_str()) {
                if (out_error) *out_error = "Setting '" + skey + "' requires string field 'type'";
                return std::nullopt;
            }
            std::string tlow = type_f->as_str();
            std::transform(tlow.begin(), tlow.end(), tlow.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

            core::DeclarativeSettingSpec spec{};
            spec.key = skey;
            spec.order = seq_order;
            seq_order += 10;

            if (tlow == "bool" || tlow == "toggle") {
                spec.type = core::DeclarativeSettingType::Bool;
            } else if (tlow == "int") {
                spec.type = core::DeclarativeSettingType::Int;
            } else if (tlow == "float") {
                spec.type = core::DeclarativeSettingType::Float;
            } else if (tlow == "string") {
                spec.type = core::DeclarativeSettingType::String;
            } else if (tlow == "enum" || tlow == "choice") {
                spec.type = core::DeclarativeSettingType::Enum;
            } else if (tlow == "file") {
                spec.type = core::DeclarativeSettingType::File;
            } else if (tlow == "title" || tlow == "header") {
                spec.type = core::DeclarativeSettingType::Header;
            } else {
                if (out_error) *out_error = "Unsupported setting type '" + type_f->as_str() + "' for '" + skey + "'";
                return std::nullopt;
            }

            if (const auto* tf = sval.find("title"); tf && tf->is_str() && !tf->as_str().empty()) {
                spec.title = tf->as_str();
            } else if (const auto* nf = sval.find("name"); nf && nf->is_str() && !nf->as_str().empty()) {
                spec.title = nf->as_str();
            } else {
                spec.title = skey;
            }
            if (const auto* df = sval.find("description"); df && df->is_str()) {
                spec.description = df->as_str();
            }
            if (const auto* cf = sval.find("category"); cf && cf->is_str() && !cf->as_str().empty()) {
                spec.category = cf->as_str();
            }
            if (const auto* sf = sval.find("submenu"); sf && sf->is_str()) {
                spec.submenu_id = sf->as_str();
            }
            if (const auto* hf = sval.find("hint"); hf && hf->is_str()) {
                spec.hint = hf->as_str();
            }
            if (const auto* mf = sval.find("mime"); mf && mf->is_str() && !mf->as_str().empty()) {
                spec.file_mime = mf->as_str();
            }
            if (const auto* rrf = sval.find("requires_restart"); rrf && rrf->is_bool()) {
                spec.requires_restart = rrf->as_bool();
            }
            if (const auto* of = sval.find("order"); of && of->is_int()) {
                spec.order = static_cast<int32_t>(of->as_int());
            }

            if (const auto* min_f = sval.find("min")) {
                if (!min_f->is_num() || !std::isfinite(min_f->as_num())) {
                    if (out_error) *out_error = "Setting '" + skey + "' field 'min' must be a finite number";
                    return std::nullopt;
                }
                spec.min_value = min_f->as_num();
                spec.has_min = true;
            }
            if (const auto* max_f = sval.find("max")) {
                if (!max_f->is_num() || !std::isfinite(max_f->as_num())) {
                    if (out_error) *out_error = "Setting '" + skey + "' field 'max' must be a finite number";
                    return std::nullopt;
                }
                spec.max_value = max_f->as_num();
                spec.has_max = true;
            }
            if (spec.has_min && spec.has_max && spec.min_value > spec.max_value) {
                if (out_error) *out_error = "Setting '" + skey + "' has min > max";
                return std::nullopt;
            }
            if (const auto* st_f = sval.find("step")) {
                if (!st_f->is_num() || !std::isfinite(st_f->as_num()) || st_f->as_num() < 0.0) {
                    if (out_error) *out_error = "Setting '" + skey + "' field 'step' must be >= 0";
                    return std::nullopt;
                }
                spec.step = st_f->as_num();
            }

            const auto* opts_f = sval.find("options");
            if (!opts_f) opts_f = sval.find("choices");
            if (opts_f) {
                if (!opts_f->is_arr()) {
                    if (out_error) *out_error = "Setting '" + skey + "' options/choices must be an array";
                    return std::nullopt;
                }
                for (const auto& opt : *opts_f->as_arr()) {
                    if (opt.is_str() && !opt.as_str().empty()) {
                        spec.options.push_back(opt.as_str());
                    }
                }
            }

            const auto* def_f = sval.find("default");
            switch (spec.type) {
                case core::DeclarativeSettingType::Bool: {
                    if (spec.options.empty()) spec.options = {"Off", "On"};
                    if (def_f) {
                        if (def_f->is_bool()) spec.default_bool = def_f->as_bool();
                        else if (def_f->is_num()) spec.default_bool = (def_f->as_int() != 0);
                        else {
                            if (out_error) *out_error = "Setting '" + skey + "' bool default must be boolean";
                            return std::nullopt;
                        }
                    }
                    spec.default_option = spec.default_bool ? 1 : 0;
                    break;
                }
                case core::DeclarativeSettingType::Enum: {
                    if (spec.options.empty()) {
                        if (out_error) *out_error = "Enum setting '" + skey + "' requires non-empty 'options' or 'choices'";
                        return std::nullopt;
                    }
                    if (def_f) {
                        if (def_f->is_str()) {
                            auto it = std::find(spec.options.begin(), spec.options.end(), def_f->as_str());
                            if (it != spec.options.end()) {
                                spec.default_option = static_cast<int32_t>(std::distance(spec.options.begin(), it));
                            }
                        } else if (def_f->is_num()) {
                            const int32_t max_i = static_cast<int32_t>(spec.options.size()) - 1;
                            spec.default_option = std::clamp(static_cast<int32_t>(def_f->as_int()), 0, max_i);
                        }
                    }
                    break;
                }
                case core::DeclarativeSettingType::Int: {
                    if (def_f && def_f->is_num()) {
                        spec.default_int = static_cast<int64_t>(std::llround(def_f->as_num()));
                    }
                    if (!spec.has_min) spec.min_value = std::min<double>(0.0, static_cast<double>(spec.default_int));
                    if (!spec.has_max) spec.max_value = std::max<double>(100.0, static_cast<double>(spec.default_int));
                    if (spec.min_value > spec.max_value) std::swap(spec.min_value, spec.max_value);
                    spec.default_int = static_cast<int64_t>(std::llround(
                        std::clamp(static_cast<double>(spec.default_int), spec.min_value, spec.max_value)));
                    spec.default_float = static_cast<double>(spec.default_int);
                    if (spec.step < 1.0) spec.step = 1.0;
                    break;
                }
                case core::DeclarativeSettingType::Float: {
                    if (def_f && def_f->is_num() && std::isfinite(def_f->as_num())) {
                        spec.default_float = def_f->as_num();
                    }
                    if (!spec.has_min) spec.min_value = std::min<double>(0.0, spec.default_float);
                    if (!spec.has_max) spec.max_value = std::max<double>(1.0, spec.default_float);
                    if (spec.min_value > spec.max_value) std::swap(spec.min_value, spec.max_value);
                    spec.default_float = std::clamp(spec.default_float, spec.min_value, spec.max_value);
                    break;
                }
                case core::DeclarativeSettingType::String:
                case core::DeclarativeSettingType::File: {
                    if (def_f && def_f->is_str()) {
                        spec.default_string = def_f->as_str();
                    }
                    break;
                }
                case core::DeclarativeSettingType::Header:
                    break;
            }
            mod.manifest.settings.push_back(std::move(spec));
        }
        std::stable_sort(mod.manifest.settings.begin(), mod.manifest.settings.end(),
                         [](const core::DeclarativeSettingSpec& a, const core::DeclarativeSettingSpec& b) {
                             return a.order < b.order;
                         });
    }

    return mod;
}

std::vector<core::ModManifest> ModScanner::scan_directory(
    std::string_view mods_root_dir,
    std::vector<std::string>* out_warnings,
    bool include_disabled) {
    std::vector<core::ModManifest> out;
    namespace fs = std::filesystem;

    std::error_code ec;
    fs::path root = core::path_from_utf8(mods_root_dir);
    if (!fs::exists(root, ec) || !fs::is_directory(root, ec)) {
        return out;
    }

    constexpr int kMaxScanDepth = 6;
    auto should_skip_dir = [](const fs::path& p) -> bool {
        const std::string name = core::path_to_utf8(p.filename());
        if (name.empty()) return true;
        if (name[0] == '.') return true;
        if (name == "__MACOSX") return true;
        return false;
    };

    auto scan_recursive = [&](auto&& self, const fs::path& dir, int depth) -> void {
        if (depth > kMaxScanDepth) return;
        std::error_code dir_ec;
        std::vector<fs::path> subdirs;
        for (const auto& entry : fs::directory_iterator(dir, dir_ec)) {
            std::error_code ent_ec;
            if (entry.is_symlink(ent_ec)) continue;
            if (!entry.is_directory(ent_ec)) continue;
            if (should_skip_dir(entry.path())) continue;
            subdirs.push_back(entry.path());
        }
        std::sort(subdirs.begin(), subdirs.end());

        for (const auto& sub : subdirs) {
            std::error_code f_ec;
            const fs::path manifest_path = sub / "mod.json";
            if (fs::is_regular_file(manifest_path, f_ec)) {
                std::ifstream ifs(manifest_path, std::ios::binary);
                if (!ifs) {
                    if (out_warnings) out_warnings->push_back("Failed to open " + core::path_to_utf8(manifest_path));
                    continue;
                }
                std::ostringstream ss;
                ss << ifs.rdbuf();

                std::string parse_err;
                auto parsed = parse_manifest_json(ss.str(), core::path_to_generic_utf8(sub), &parse_err);
                if (!parsed) {
                    if (out_warnings) {
                        out_warnings->push_back("Invalid manifest " + core::path_to_utf8(manifest_path) + ": " + parse_err);
                    }
                    continue;
                }
                if (!include_disabled && !parsed->enabled) {
                    continue;
                }

                // Only keep asset_root if the directory actually exists on disk
                if (!parsed->manifest.asset_root.empty() &&
                    !fs::is_directory(core::path_from_utf8(parsed->manifest.asset_root), f_ec)) {
                    parsed->manifest.asset_root.clear();
                }
                out.push_back(std::move(parsed->manifest));
                // Do not recurse inside a discovered mod directory (assets/subfolders belong to the mod)
                continue;
            }

            // Grouping/organization folder: recurse into nested subdirectories
            self(self, sub, depth + 1);
        }
    };

    scan_recursive(scan_recursive, root, 0);
    return out;
}

} // namespace ark::runtime
