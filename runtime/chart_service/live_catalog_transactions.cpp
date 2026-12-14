#include "chart_service/live_catalog_internal.hpp"

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>
#include <unordered_map>

#include "ark/core/fs_utf8.hpp"
#include "chart_service/catalog_port.hpp"
#include "chart_service/live_catalog_json.hpp"
#include "data/json.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {
namespace {

constexpr size_t kMaxUndoHistory = 32;

bool has_errors(const std::vector<CatalogValidationIssue>& issues) {
    return std::any_of(issues.begin(), issues.end(),
                       [](const CatalogValidationIssue& i) { return i.severity == "error"; });
}

void add_issue(std::vector<CatalogValidationIssue>& issues,
               std::string code,
               std::string kind,
               std::string_view id,
               std::string field_path,
               std::string message,
               int32_t op_index = -1,
               std::string severity = "error") {
    issues.push_back(CatalogValidationIssue{
        .code = std::move(code),
        .severity = std::move(severity),
        .record_kind = std::move(kind),
        .record_id = std::string(id),
        .field_path = std::move(field_path),
        .message = std::move(message),
        .op_index = op_index,
    });
}

bool is_safe_relative_asset(std::string_view rel) {
    if (rel.empty()) return false;
    if (rel.front() == '/' || rel.front() == '\\') return false;
    if (rel.size() >= 2 && rel[1] == ':') return false;
    for (size_t pos = 0; pos < rel.size();) {
        const size_t sep = rel.find_first_of("/\\", pos);
        const std::string_view part = (sep == std::string_view::npos) ? rel.substr(pos) : rel.substr(pos, sep - pos);
        if (part == "..") return false;
        if (sep == std::string_view::npos) break;
        pos = sep + 1;
    }
    return true;
}

void apply_song_update_fields(LiveSongSpec& dst, const LiveSongUpdateSpec& patch) {
    if (patch.pack_id) dst.pack_id = *patch.pack_id;
    if (patch.directory) dst.directory = *patch.directory;
    if (patch.aff_filename) dst.aff_filename = *patch.aff_filename;
    if (patch.jacket_filename) dst.jacket_filename = *patch.jacket_filename;
    if (patch.small_jacket_filename) dst.small_jacket_filename = *patch.small_jacket_filename;
    if (patch.audio_filename) dst.audio_filename = *patch.audio_filename;
    if (patch.preview_audio_filename) dst.preview_audio_filename = *patch.preview_audio_filename;
    if (patch.background_filename) dst.background_filename = *patch.background_filename;
    if (patch.aff_files) dst.aff_files = *patch.aff_files;
    if (patch.jacket_files) dst.jacket_files = *patch.jacket_files;
    if (patch.small_jacket_files) dst.small_jacket_files = *patch.small_jacket_files;
    if (patch.audio_files) dst.audio_files = *patch.audio_files;
    if (patch.background_files) dst.background_files = *patch.background_files;
    if (patch.revision) dst.revision = *patch.revision;
    if (patch.rating_class) dst.rating_class = *patch.rating_class;
    if (patch.declared_class_mask) dst.declared_class_mask = *patch.declared_class_mask;
    if (patch.keep_local_scores) dst.keep_local_scores = *patch.keep_local_scores;
}

void apply_pack_update_fields(LivePackSpec& dst, const LivePackUpdateSpec& patch) {
    if (!patch.cover_path.empty()) dst.cover_path = patch.cover_path;
    if (patch.custom_category) dst.custom_category = *patch.custom_category;
    if (!patch.after_pack_id.empty() || !patch.before_pack_id.empty()) {
        dst.after_pack_id = patch.after_pack_id;
        dst.before_pack_id = patch.before_pack_id;
    }
}

LiveSongUpdateSpec make_full_song_update(const LiveSongSpec& spec) {
    LiveSongUpdateSpec u;
    u.owner_mod_id = spec.owner_mod_id;
    u.song_id = spec.song_id;
    u.pack_id = spec.pack_id;
    u.song_json = spec.song_json;
    u.directory = spec.directory;
    u.aff_filename = spec.aff_filename;
    u.jacket_filename = spec.jacket_filename;
    u.small_jacket_filename = spec.small_jacket_filename;
    u.audio_filename = spec.audio_filename;
    u.preview_audio_filename = spec.preview_audio_filename;
    u.background_filename = spec.background_filename;
    u.aff_files = spec.aff_files;
    u.jacket_files = spec.jacket_files;
    u.small_jacket_files = spec.small_jacket_files;
    u.audio_files = spec.audio_files;
    u.background_files = spec.background_files;
    u.revision = spec.revision;
    u.rating_class = spec.rating_class;
    u.declared_class_mask = spec.declared_class_mask;
    u.keep_local_scores = spec.keep_local_scores;
    return u;
}

bool live_pack_equal(const LivePackSpec& a, const LivePackSpec& b) {
    return a.owner_mod_id == b.owner_mod_id &&
           a.pack_id == b.pack_id &&
           a.pack_json == b.pack_json &&
           a.after_pack_id == b.after_pack_id &&
           a.before_pack_id == b.before_pack_id &&
           a.cover_path == b.cover_path &&
           a.custom_category == b.custom_category;
}

bool live_song_equal(const LiveSongSpec& a, const LiveSongSpec& b) {
    return a.owner_mod_id == b.owner_mod_id &&
           a.song_id == b.song_id &&
           a.pack_id == b.pack_id &&
           a.song_json == b.song_json &&
           a.directory == b.directory &&
           a.aff_filename == b.aff_filename &&
           a.jacket_filename == b.jacket_filename &&
           a.small_jacket_filename == b.small_jacket_filename &&
           a.audio_filename == b.audio_filename &&
           a.preview_audio_filename == b.preview_audio_filename &&
           a.background_filename == b.background_filename &&
           a.aff_files == b.aff_files &&
           a.jacket_files == b.jacket_files &&
           a.small_jacket_files == b.small_jacket_files &&
           a.audio_files == b.audio_files &&
           a.background_files == b.background_files &&
           a.revision == b.revision &&
           a.rating_class == b.rating_class &&
           a.declared_class_mask == b.declared_class_mask &&
           a.keep_local_scores == b.keep_local_scores;
}

std::string extract_song_set_from_json(std::string_view raw_json) {
    auto parsed = json::parse(raw_json);
    if (!parsed || !parsed->is_obj()) return {};
    if (const auto* s = parsed->find("set"); s && s->is_str()) return s->as_str();
    return {};
}

struct StagedTransaction {
    uint64_t base_revision = 0;
    std::map<std::string, LivePackSpec> orig_packs;
    std::map<std::string, LiveSongSpec> orig_songs;
    std::map<std::string, LivePackSpec> staged_packs;
    std::map<std::string, LiveSongSpec> staged_songs;
    std::set<std::string> touched_packs;
    std::set<std::string> touched_songs;
};

} // namespace

bool LiveCatalogService::run_parser_ext_json(std::string_view target,
                                             std::string_view origin,
                                             std::string_view record_id,
                                             std::string_view owner_mod_id,
                                             std::string& io_json,
                                             std::string* out_error,
                                             std::vector<CatalogValidationIssue>* out_issues,
                                             int32_t op_index) const {
    if (!parser_ext_ || live_catalog_detail::ScopedLiveParserFlags::tls_skip_hooks() ||
        !parser_ext_->has_hooks_for(target)) {
        return true;
    }
    ParserSourceContext ctx;
    ctx.target = std::string(target);
    ctx.origin = std::string(origin);
    ctx.format = "json";
    ctx.record_id = std::string(record_id);
    ctx.owner_mod_id = std::string(owner_mod_id);
    const auto res = parser_ext_->process_source(target, io_json, ctx);
    if (out_issues) {
        for (const auto& d : res.diagnostics) {
            if (d.severity == "error") {
                add_issue(*out_issues, d.code.empty() ? "parser_error" : d.code,
                          std::string(target), record_id,
                          d.path.empty() ? "/" : d.path, d.message, op_index, d.severity);
            }
        }
    }
    if (!res.ok) {
        if (out_error) *out_error = res.error.empty() ? "Parser extension rejected record" : res.error;
        if (out_issues && !has_errors(*out_issues)) {
            add_issue(*out_issues, "parser_error", std::string(target), record_id, "/",
                      res.error.empty() ? "Parser extension rejected record" : res.error, op_index);
        }
        return false;
    }
    if (!res.text.empty()) {
        io_json = res.text;
    }
    return true;
}

size_t LiveCatalogService::undo_history_size(std::string_view owner_mod_id) const {
    std::lock_guard lock(data_mutex_);
    if (owner_mod_id.empty()) return undo_history_.size();
    return static_cast<size_t>(std::count_if(
        undo_history_.begin(), undo_history_.end(),
        [&](const UndoRecord& r) { return r.owner_mod_id == owner_mod_id; }));
}

CatalogTransactionResult LiveCatalogService::validate_changes(const CatalogTransactionRequest& req) const {
    CatalogTransactionResult res;
    StagedTransaction st;
    {
        std::lock_guard lock(data_mutex_);
        st.base_revision = revision_;
        st.orig_packs = registered_packs_;
        for (const auto& [sid, rec] : active_songs_) {
            if (rec) st.orig_songs.emplace(sid, rec->spec);
        }
    }
    res.previous_revision = st.base_revision;
    res.revision = st.base_revision;

    if (req.expected_revision && *req.expected_revision != st.base_revision) {
        res.conflict = true;
        res.error = "Catalog revision conflict: expected " + std::to_string(*req.expected_revision) +
                    ", current is " + std::to_string(st.base_revision);
        add_issue(res.issues, "revision_conflict", "", "", "/", res.error, -1);
        return res;
    }

    st.staged_packs = st.orig_packs;
    st.staged_songs = st.orig_songs;

    // Collect known base pack IDs & their parent links for cross-record cycle/ref checks
    std::unordered_map<std::string, std::string> base_pack_parents;
    std::set<std::string> base_pack_ids;
    if (catalog_) {
        for (const auto& p : catalog_->list_packs()) {
            if (!p.is_custom) {
                base_pack_ids.insert(p.id);
                if (!p.pack_parent.empty()) base_pack_parents[p.id] = p.pack_parent;
            }
        }
        if (auto orig_packs = catalog_->list_original_pack_ids()) {
            base_pack_ids.insert(orig_packs->begin(), orig_packs->end());
        }
    }

    for (size_t i = 0; i < req.ops.size(); ++i) {
        const auto& op = req.ops[i];
        const int32_t op_idx = static_cast<int32_t>(i + 1);
        const std::string kind_str = op.kind == CatalogRecordKind::Song ? "song" : "pack";

        std::string rec_id = op.id;
        if (rec_id.empty()) {
            if (op.kind == CatalogRecordKind::Song) {
                if (op.song_spec) rec_id = op.song_spec->song_id;
                else if (op.song_update) rec_id = op.song_update->song_id;
            } else {
                if (op.pack_spec) rec_id = op.pack_spec->pack_id;
                else if (op.pack_update) rec_id = op.pack_update->pack_id;
            }
        }
        if (rec_id.empty() || !is_valid_custom_song_id(rec_id)) {
            add_issue(res.issues, "invalid_id", kind_str, rec_id, "/id",
                      "Invalid or empty " + kind_str + " id", op_idx);
            continue;
        }

        if (op.kind == CatalogRecordKind::Pack) {
            if (is_reserved_official_pack_id(rec_id)) {
                add_issue(res.issues, "official_id", "pack", rec_id, "/id",
                          "Refused: cannot mutate official or reserved pack '" + rec_id + "'", op_idx);
                continue;
            }

            if (op.op == CatalogChangeOpKind::Insert) {
                if (st.staged_packs.contains(rec_id)) {
                    add_issue(res.issues, "duplicate_id", "pack", rec_id, "/id",
                              "Pack '" + rec_id + "' already exists", op_idx);
                    continue;
                }
                LivePackSpec spec = op.pack_spec.value_or(LivePackSpec{});
                spec.pack_id = rec_id;
                if (spec.owner_mod_id.empty()) spec.owner_mod_id = req.owner_mod_id;
                if (spec.pack_json.empty()) spec.pack_json = "{\"id\":\"" + rec_id + "\"}";
                if (!req.skip_parser_hooks &&
                    !run_parser_ext_json("pack", "live_transaction", rec_id, spec.owner_mod_id,
                                         spec.pack_json, nullptr, &res.issues, op_idx)) {
                    continue;
                }
                auto norm = validate_and_normalize_live_pack_json(spec.pack_json, rec_id, op_idx, res.issues);
                if (!norm) continue;
                spec.pack_json = std::move(*norm);
                st.staged_packs[rec_id] = std::move(spec);
                st.touched_packs.insert(rec_id);
            } else if (op.op == CatalogChangeOpKind::Update || op.op == CatalogChangeOpKind::Patch) {
                auto pit = st.staged_packs.find(rec_id);
                if (pit == st.staged_packs.end()) {
                    add_issue(res.issues, "not_found", "pack", rec_id, "/id",
                              "Custom pack '" + rec_id + "' does not exist", op_idx);
                    continue;
                }
                if (!req.owner_mod_id.empty() && !pit->second.owner_mod_id.empty() &&
                    pit->second.owner_mod_id != req.owner_mod_id) {
                    add_issue(res.issues, "owner_mismatch", "pack", rec_id, "/",
                              "Refused: pack '" + rec_id + "' is owned by another mod", op_idx);
                    continue;
                }
                LivePackSpec next = pit->second;
                if (op.op == CatalogChangeOpKind::Update && op.pack_spec) {
                    next = *op.pack_spec;
                    next.pack_id = rec_id;
                    if (next.owner_mod_id.empty()) next.owner_mod_id = pit->second.owner_mod_id;
                    if (next.pack_json.empty()) next.pack_json = pit->second.pack_json;
                } else if (op.pack_update) {
                    if (!op.pack_update->pack_json.empty()) next.pack_json = op.pack_update->pack_json;
                    apply_pack_update_fields(next, *op.pack_update);
                }
                if (!op.json_ops.empty()) {
                    std::string perr, ppath;
                    auto patched = apply_json_patch_to_string(next.pack_json, op.json_ops, &perr, &ppath);
                    if (!patched) {
                        add_issue(res.issues, "patch_failed", "pack", rec_id, ppath.empty() ? "/" : ppath, perr, op_idx);
                        continue;
                    }
                    next.pack_json = std::move(*patched);
                }
                if (!req.skip_parser_hooks &&
                    !run_parser_ext_json("pack", "live_transaction", rec_id, next.owner_mod_id,
                                         next.pack_json, nullptr, &res.issues, op_idx)) {
                    continue;
                }
                auto norm = validate_and_normalize_live_pack_json(next.pack_json, rec_id, op_idx, res.issues);
                if (!norm) continue;
                next.pack_json = std::move(*norm);
                st.staged_packs[rec_id] = std::move(next);
                st.touched_packs.insert(rec_id);
            } else if (op.op == CatalogChangeOpKind::Remove) {
                auto pit = st.staged_packs.find(rec_id);
                if (pit == st.staged_packs.end()) {
                    add_issue(res.issues, "not_found", "pack", rec_id, "/id",
                              "Custom pack '" + rec_id + "' does not exist", op_idx);
                    continue;
                }
                if (!req.owner_mod_id.empty() && !pit->second.owner_mod_id.empty() &&
                    pit->second.owner_mod_id != req.owner_mod_id) {
                    add_issue(res.issues, "owner_mismatch", "pack", rec_id, "/",
                              "Refused: pack '" + rec_id + "' is owned by another mod", op_idx);
                    continue;
                }
                std::vector<std::string> member_songs;
                for (const auto& [sid, sspec] : st.staged_songs) {
                    if (sspec.pack_id == rec_id) member_songs.push_back(sid);
                }
                if (!member_songs.empty()) {
                    if (op.pack_remove_policy == PackRemovePolicy::Reject) {
                        add_issue(res.issues, "pack_not_empty", "pack", rec_id, "/",
                                  "Pack '" + rec_id + "' still contains " + std::to_string(member_songs.size()) +
                                      " song(s); specify cascade or reassign policy", op_idx);
                        continue;
                    }
                    if (op.pack_remove_policy == PackRemovePolicy::Cascade) {
                        bool foreign = false;
                        for (const auto& sid : member_songs) {
                            const auto& sspec = st.staged_songs[sid];
                            if (!req.owner_mod_id.empty() && !sspec.owner_mod_id.empty() &&
                                sspec.owner_mod_id != req.owner_mod_id) {
                                add_issue(res.issues, "owner_mismatch", "song", sid, "/",
                                          "Cannot cascade-remove song '" + sid + "' owned by another mod", op_idx);
                                foreign = true;
                            }
                        }
                        if (foreign) continue;
                        for (const auto& sid : member_songs) {
                            st.staged_songs.erase(sid);
                            st.touched_songs.insert(sid);
                        }
                    } else if (op.pack_remove_policy == PackRemovePolicy::Reassign) {
                        if (op.reassign_pack_id.empty() || op.reassign_pack_id == rec_id ||
                            is_reserved_official_pack_id(op.reassign_pack_id) ||
                            !st.staged_packs.contains(op.reassign_pack_id)) {
                            add_issue(res.issues, "invalid_reassign_pack", "pack", rec_id, "/reassign_pack_id",
                                      "Reassign target pack '" + op.reassign_pack_id +
                                          "' must be an existing custom pack different from '" + rec_id + "'", op_idx);
                            continue;
                        }
                        bool failed = false;
                        for (const auto& sid : member_songs) {
                            auto& sspec = st.staged_songs[sid];
                            if (!req.owner_mod_id.empty() && !sspec.owner_mod_id.empty() &&
                                sspec.owner_mod_id != req.owner_mod_id) {
                                add_issue(res.issues, "owner_mismatch", "song", sid, "/",
                                          "Cannot reassign song '" + sid + "' owned by another mod", op_idx);
                                failed = true;
                                continue;
                            }
                            std::string rw_err;
                            auto rw = rewrite_live_song_pack_json(sspec.song_json, sid, op.reassign_pack_id, &rw_err);
                            if (!rw) {
                                add_issue(res.issues, "invalid_field", "song", sid, "/set", rw_err, op_idx);
                                failed = true;
                                continue;
                            }
                            sspec.pack_id = op.reassign_pack_id;
                            sspec.song_json = std::move(*rw);
                            st.touched_songs.insert(sid);
                        }
                        if (failed) continue;
                        st.touched_packs.insert(op.reassign_pack_id);
                    }
                }
                st.staged_packs.erase(rec_id);
                st.touched_packs.insert(rec_id);
            }
        } else {
            if (is_official_song_id(rec_id)) {
                add_issue(res.issues, "official_id", "song", rec_id, "/id",
                          "Refused: song '" + rec_id + "' belongs to the official catalog", op_idx);
                continue;
            }

            if (op.op == CatalogChangeOpKind::Insert) {
                if (st.staged_songs.contains(rec_id)) {
                    add_issue(res.issues, "duplicate_id", "song", rec_id, "/id",
                              "Song '" + rec_id + "' already exists", op_idx);
                    continue;
                }
                LiveSongSpec spec = op.song_spec.value_or(LiveSongSpec{});
                spec.song_id = rec_id;
                if (spec.owner_mod_id.empty()) spec.owner_mod_id = req.owner_mod_id;
                if (spec.pack_id.empty()) spec.pack_id = extract_song_set_from_json(spec.song_json);
                if (spec.pack_id.empty()) {
                    add_issue(res.issues, "invalid_field", "song", rec_id, "/set",
                              "pack_id / set is required for song insert", op_idx);
                    continue;
                }
                if (spec.rating_class < 0 || spec.rating_class > 4) {
                    add_issue(res.issues, "invalid_difficulty", "song", rec_id, "/rating_class",
                              "rating_class must be 0..4", op_idx);
                    continue;
                }
                if (!req.skip_parser_hooks &&
                    !run_parser_ext_json("song", "live_transaction", rec_id, spec.owner_mod_id,
                                         spec.song_json, nullptr, &res.issues, op_idx)) {
                    continue;
                }
                auto norm = validate_and_normalize_live_song_json(spec.song_json, rec_id, spec.pack_id, op_idx, res.issues);
                if (!norm) continue;
                spec.song_json = std::move(*norm);
                st.staged_songs[rec_id] = std::move(spec);
                st.touched_songs.insert(rec_id);
            } else if (op.op == CatalogChangeOpKind::Update || op.op == CatalogChangeOpKind::Patch) {
                auto sit = st.staged_songs.find(rec_id);
                if (sit == st.staged_songs.end()) {
                    add_issue(res.issues, "not_found", "song", rec_id, "/id",
                              "Song '" + rec_id + "' is not hot-registered", op_idx);
                    continue;
                }
                if (!req.owner_mod_id.empty() && !sit->second.owner_mod_id.empty() &&
                    sit->second.owner_mod_id != req.owner_mod_id) {
                    add_issue(res.issues, "owner_mismatch", "song", rec_id, "/",
                              "Refused: song '" + rec_id + "' is owned by another mod", op_idx);
                    continue;
                }
                LiveSongSpec next = sit->second;
                const std::string prev_pack_id = next.pack_id;
                bool json_explicitly_changed = false;
                if (op.op == CatalogChangeOpKind::Update && op.song_spec) {
                    next = *op.song_spec;
                    next.song_id = rec_id;
                    if (next.owner_mod_id.empty()) next.owner_mod_id = sit->second.owner_mod_id;
                    if (next.pack_id.empty()) next.pack_id = extract_song_set_from_json(next.song_json);
                    if (next.pack_id.empty()) next.pack_id = prev_pack_id;
                    if (next.song_json.empty()) next.song_json = sit->second.song_json;
                    else json_explicitly_changed = true;
                } else if (op.song_update) {
                    apply_song_update_fields(next, *op.song_update);
                    if (op.song_update->song_json && !op.song_update->song_json->empty()) {
                        next.song_json = *op.song_update->song_json;
                        json_explicitly_changed = true;
                    }
                }
                if (!op.json_ops.empty()) {
                    std::string perr, ppath;
                    auto patched = apply_json_patch_to_string(next.song_json, op.json_ops, &perr, &ppath);
                    if (!patched) {
                        add_issue(res.issues, "patch_failed", "song", rec_id, ppath.empty() ? "/" : ppath, perr, op_idx);
                        continue;
                    }
                    next.song_json = std::move(*patched);
                    json_explicitly_changed = true;
                    if (auto patched_set = extract_song_set_from_json(next.song_json); !patched_set.empty()) {
                        next.pack_id = std::move(patched_set);
                    }
                }
                if (next.pack_id != prev_pack_id && is_reserved_official_pack_id(next.pack_id)) {
                    add_issue(res.issues, "official_id", "song", rec_id, "/set",
                              "Refused: cannot move custom song to official/reserved pack '" + next.pack_id + "'", op_idx);
                    continue;
                }
                if (next.pack_id != prev_pack_id && !json_explicitly_changed) {
                    std::string rw_err;
                    auto rw = rewrite_live_song_pack_json(next.song_json, rec_id, next.pack_id, &rw_err);
                    if (!rw) {
                        add_issue(res.issues, "invalid_field", "song", rec_id, "/set", rw_err, op_idx);
                        continue;
                    }
                    next.song_json = std::move(*rw);
                }
                if (next.rating_class < 0 || next.rating_class > 4) {
                    add_issue(res.issues, "invalid_difficulty", "song", rec_id, "/rating_class",
                              "rating_class must be 0..4", op_idx);
                    continue;
                }
                if (!req.skip_parser_hooks &&
                    !run_parser_ext_json("song", "live_transaction", rec_id, next.owner_mod_id,
                                         next.song_json, nullptr, &res.issues, op_idx)) {
                    continue;
                }
                auto norm = validate_and_normalize_live_song_json(next.song_json, rec_id, next.pack_id, op_idx, res.issues);
                if (!norm) continue;
                next.song_json = std::move(*norm);
                st.staged_songs[rec_id] = std::move(next);
                st.touched_songs.insert(rec_id);
            } else if (op.op == CatalogChangeOpKind::Remove) {
                auto sit = st.staged_songs.find(rec_id);
                if (sit == st.staged_songs.end()) {
                    add_issue(res.issues, "not_found", "song", rec_id, "/id",
                              "Song '" + rec_id + "' is not hot-registered", op_idx);
                    continue;
                }
                if (!req.owner_mod_id.empty() && !sit->second.owner_mod_id.empty() &&
                    sit->second.owner_mod_id != req.owner_mod_id) {
                    add_issue(res.issues, "owner_mismatch", "song", rec_id, "/",
                              "Refused: song '" + rec_id + "' is owned by another mod", op_idx);
                    continue;
                }
                st.staged_songs.erase(rec_id);
                st.touched_songs.insert(rec_id);
            }
        }
    }

    // Cross-record validation on post-stage state:
    // 1. Pack parent graph cycle detection + pack positioning + parent refs
    std::unordered_map<std::string, std::string> all_parents = base_pack_parents;
    std::set<std::string> all_known_packs = base_pack_ids;
    for (const auto& [pid, pspec] : st.staged_packs) {
        all_known_packs.insert(pid);
        const std::string parent = extract_pack_parent_from_json(pspec.pack_json);
        if (!parent.empty()) all_parents[pid] = parent;
        else all_parents.erase(pid);

        if (pid == pspec.after_pack_id || pid == pspec.before_pack_id) {
            add_issue(res.issues, "invalid_position", "pack", pid,
                      pid == pspec.after_pack_id ? "/after_pack_id" : "/before_pack_id",
                      "Cannot position pack '" + pid + "' relative to itself");
        }
    }

    // 3-color cycle detection across staged packs
    std::unordered_map<std::string, uint8_t> color; // 0=unvisited, 1=visiting, 2=done
    for (const auto& [pid, _] : st.staged_packs) {
        if (color[pid] != 0) continue;
        std::vector<std::string> chain;
        std::string cur = pid;
        while (!cur.empty()) {
            const uint8_t c = color[cur];
            if (c == 1) {
                add_issue(res.issues, "pack_parent_cycle", "pack", cur, "/pack_parent",
                          "Cycle detected in pack_parent chain involving '" + cur + "'");
                break;
            }
            if (c == 2) break;
            color[cur] = 1;
            chain.push_back(cur);
            auto it = all_parents.find(cur);
            cur = (it != all_parents.end()) ? it->second : std::string{};
        }
        for (const auto& node : chain) color[node] = 2;
    }

    if (req.strict_refs) {
        for (const auto& pid : st.touched_packs) {
            auto pit = st.staged_packs.find(pid);
            if (pit == st.staged_packs.end()) continue;
            const std::string parent = extract_pack_parent_from_json(pit->second.pack_json);
            if (!parent.empty() && !all_known_packs.contains(parent)) {
                add_issue(res.issues, "missing_pack_ref", "pack", pid, "/pack_parent",
                          "pack_parent '" + parent + "' does not exist");
            }
        }
        for (const auto& sid : st.touched_songs) {
            auto sit = st.staged_songs.find(sid);
            if (sit == st.staged_songs.end()) continue;
            if (!all_known_packs.contains(sit->second.pack_id)) {
                add_issue(res.issues, "missing_pack_ref", "song", sid, "/set",
                          "Referenced pack '" + sit->second.pack_id + "' does not exist");
            }
        }
    }

    // 2. Media verification if requested
    if (req.verify_media) {
        namespace fs = std::filesystem;
        auto check_file = [&](const std::string& kind, const std::string& id,
                              const std::string& fpath, const fs::path& full) {
            std::error_code ec;
            if (!fs::is_regular_file(full, ec)) {
                add_issue(res.issues, "missing_media", kind, id, fpath,
                          "Referenced media file not found: " + full.generic_string());
            }
        };
        for (const auto& pid : st.touched_packs) {
            auto pit = st.staged_packs.find(pid);
            if (pit == st.staged_packs.end() || pit->second.cover_path.empty()) continue;
            check_file("pack", pid, "/cover_path", core::path_from_utf8(pit->second.cover_path));
        }
        for (const auto& sid : st.touched_songs) {
            auto sit = st.staged_songs.find(sid);
            if (sit == st.staged_songs.end()) continue;
            const auto& spec = sit->second;
            if (spec.directory.empty()) continue;
            const fs::path base_dir = core::path_from_utf8(spec.directory);
            std::error_code ec;
            if (!fs::is_directory(base_dir, ec)) {
                add_issue(res.issues, "missing_media", "song", sid, "/directory",
                          "Song directory not found: " + spec.directory);
                continue;
            }
            auto check_rel = [&](const std::string& fpath, const std::string& rel) {
                if (rel.empty()) return;
                if (!is_safe_relative_asset(rel)) {
                    add_issue(res.issues, "invalid_media_path", "song", sid, fpath,
                              "Unsafe relative asset path: " + rel);
                    return;
                }
                check_file("song", sid, fpath, base_dir / core::path_from_utf8(rel));
            };
            check_rel("/aff_filename", spec.aff_filename);
            check_rel("/jacket_filename", spec.jacket_filename);
            check_rel("/small_jacket_filename", spec.small_jacket_filename);
            check_rel("/audio_filename", spec.audio_filename);
            check_rel("/preview_audio_filename", spec.preview_audio_filename);
            check_rel("/background_filename", spec.background_filename);
            for (const auto& [rc, f] : spec.aff_files) check_rel("/aff_files/" + std::to_string(rc), f);
            for (const auto& [rc, f] : spec.jacket_files) check_rel("/jacket_files/" + std::to_string(rc), f);
            for (const auto& [rc, f] : spec.small_jacket_files) check_rel("/small_jacket_files/" + std::to_string(rc), f);
            for (const auto& [rc, f] : spec.audio_files) check_rel("/audio_files/" + std::to_string(rc), f);
            for (const auto& [rc, f] : spec.background_files) check_rel("/background_files/" + std::to_string(rc), f);
        }
    }

    res.affected_pack_ids.assign(st.touched_packs.begin(), st.touched_packs.end());
    res.affected_song_ids.assign(st.touched_songs.begin(), st.touched_songs.end());
    res.ok = !has_errors(res.issues);
    if (!res.ok) {
        for (const auto& iss : res.issues) {
            if (iss.severity == "error") {
                res.error = iss.message;
                break;
            }
        }
    }
    return res;
}

CatalogTransactionResult LiveCatalogService::apply_changes(const CatalogTransactionRequest& req) {
    CatalogTransactionResult out;
    std::string gl_err;
    const bool ran = run_on_gl_thread([this, &req, &out](std::string*) {
        out = apply_changes_gl(req);
        return true;
    }, &gl_err);
    if (!ran) {
        out.ok = false;
        out.error = gl_err.empty() ? "GL thread dispatch failed" : gl_err;
    }
    return out;
}

CatalogTransactionResult LiveCatalogService::undo_changes(std::string_view owner_mod_id,
                                                          std::optional<uint64_t> target_revision) {
    CatalogTransactionResult out;
    const std::string owner_copy(owner_mod_id);
    std::string gl_err;
    const bool ran = run_on_gl_thread([this, owner_copy, target_revision, &out](std::string*) {
        out = undo_changes_gl(owner_copy, target_revision);
        return true;
    }, &gl_err);
    if (!ran) {
        out.ok = false;
        out.error = gl_err.empty() ? "GL thread dispatch failed" : gl_err;
    }
    return out;
}

CatalogTransactionResult LiveCatalogService::apply_changes_gl(const CatalogTransactionRequest& req) {
    // Phase 1: Full dry-run validation (zero side effects!)
    CatalogTransactionResult validation = validate_changes(req);
    if (!validation.ok) {
        return validation;
    }
    if (req.ops.empty()) {
        return validation;
    }

    // Re-stage deterministically on GL thread under single-threaded GL ownership
    StagedTransaction st;
    {
        std::lock_guard lock(data_mutex_);
        st.base_revision = revision_;
        st.orig_packs = registered_packs_;
        for (const auto& [sid, rec] : active_songs_) {
            if (rec) st.orig_songs.emplace(sid, rec->spec);
        }
    }
    if (req.expected_revision && *req.expected_revision != st.base_revision) {
        CatalogTransactionResult conflict_res;
        conflict_res.ok = false;
        conflict_res.conflict = true;
        conflict_res.previous_revision = st.base_revision;
        conflict_res.revision = st.base_revision;
        conflict_res.error = "Catalog revision conflict before commit";
        add_issue(conflict_res.issues, "revision_conflict", "", "", "/", conflict_res.error);
        return conflict_res;
    }

    st.staged_packs = st.orig_packs;
    st.staged_songs = st.orig_songs;
    for (const auto& op : req.ops) {
        std::string rec_id = op.id;
        if (rec_id.empty()) {
            if (op.kind == CatalogRecordKind::Song) {
                if (op.song_spec) rec_id = op.song_spec->song_id;
                else if (op.song_update) rec_id = op.song_update->song_id;
            } else {
                if (op.pack_spec) rec_id = op.pack_spec->pack_id;
                else if (op.pack_update) rec_id = op.pack_update->pack_id;
            }
        }
        if (op.kind == CatalogRecordKind::Pack) {
            if (op.op == CatalogChangeOpKind::Insert) {
                LivePackSpec spec = op.pack_spec.value_or(LivePackSpec{});
                spec.pack_id = rec_id;
                if (spec.owner_mod_id.empty()) spec.owner_mod_id = req.owner_mod_id;
                if (spec.pack_json.empty()) spec.pack_json = "{\"id\":\"" + rec_id + "\"}";
                if (!req.skip_parser_hooks) {
                    (void)run_parser_ext_json("pack", "live_transaction", rec_id, spec.owner_mod_id, spec.pack_json);
                }
                spec.pack_json = *normalize_live_pack_json(spec.pack_json, rec_id);
                st.staged_packs[rec_id] = std::move(spec);
            } else if (op.op == CatalogChangeOpKind::Update || op.op == CatalogChangeOpKind::Patch) {
                LivePackSpec next = st.staged_packs.at(rec_id);
                if (op.op == CatalogChangeOpKind::Update && op.pack_spec) {
                    const std::string keep_owner = next.owner_mod_id;
                    const std::string keep_json = next.pack_json;
                    next = *op.pack_spec;
                    next.pack_id = rec_id;
                    if (next.owner_mod_id.empty()) next.owner_mod_id = keep_owner;
                    if (next.pack_json.empty()) next.pack_json = keep_json;
                } else if (op.pack_update) {
                    if (!op.pack_update->pack_json.empty()) next.pack_json = op.pack_update->pack_json;
                    apply_pack_update_fields(next, *op.pack_update);
                }
                if (!op.json_ops.empty()) {
                    next.pack_json = *apply_json_patch_to_string(next.pack_json, op.json_ops);
                }
                if (!req.skip_parser_hooks) {
                    (void)run_parser_ext_json("pack", "live_transaction", rec_id, next.owner_mod_id, next.pack_json);
                }
                next.pack_json = *normalize_live_pack_json(next.pack_json, rec_id);
                st.staged_packs[rec_id] = std::move(next);
            } else if (op.op == CatalogChangeOpKind::Remove) {
                if (op.pack_remove_policy == PackRemovePolicy::Cascade) {
                    std::erase_if(st.staged_songs, [&](const auto& kv) { return kv.second.pack_id == rec_id; });
                } else if (op.pack_remove_policy == PackRemovePolicy::Reassign) {
                    for (auto& [sid, sspec] : st.staged_songs) {
                        if (sspec.pack_id == rec_id) {
                            sspec.pack_id = op.reassign_pack_id;
                            sspec.song_json = *rewrite_live_song_pack_json(sspec.song_json, sid, op.reassign_pack_id);
                        }
                    }
                }
                st.staged_packs.erase(rec_id);
            }
        } else {
            if (op.op == CatalogChangeOpKind::Insert) {
                LiveSongSpec spec = op.song_spec.value_or(LiveSongSpec{});
                spec.song_id = rec_id;
                if (spec.owner_mod_id.empty()) spec.owner_mod_id = req.owner_mod_id;
                if (spec.pack_id.empty()) spec.pack_id = extract_song_set_from_json(spec.song_json);
                if (!req.skip_parser_hooks) {
                    (void)run_parser_ext_json("song", "live_transaction", rec_id, spec.owner_mod_id, spec.song_json);
                }
                spec.song_json = *normalize_live_song_json(spec.song_json, rec_id, spec.pack_id);
                st.staged_songs[rec_id] = std::move(spec);
            } else if (op.op == CatalogChangeOpKind::Update || op.op == CatalogChangeOpKind::Patch) {
                LiveSongSpec next = st.staged_songs.at(rec_id);
                const std::string prev_pack_id = next.pack_id;
                bool json_explicit = false;
                if (op.op == CatalogChangeOpKind::Update && op.song_spec) {
                    const std::string keep_owner = next.owner_mod_id;
                    const std::string keep_json = next.song_json;
                    next = *op.song_spec;
                    next.song_id = rec_id;
                    if (next.owner_mod_id.empty()) next.owner_mod_id = keep_owner;
                    if (next.pack_id.empty()) next.pack_id = extract_song_set_from_json(next.song_json);
                    if (next.pack_id.empty()) next.pack_id = prev_pack_id;
                    if (next.song_json.empty()) next.song_json = keep_json;
                    else json_explicit = true;
                } else if (op.song_update) {
                    apply_song_update_fields(next, *op.song_update);
                    if (op.song_update->song_json && !op.song_update->song_json->empty()) {
                        next.song_json = *op.song_update->song_json;
                        json_explicit = true;
                    }
                }
                if (!op.json_ops.empty()) {
                    next.song_json = *apply_json_patch_to_string(next.song_json, op.json_ops);
                    json_explicit = true;
                    if (auto ps = extract_song_set_from_json(next.song_json); !ps.empty()) next.pack_id = std::move(ps);
                }
                if (next.pack_id != prev_pack_id && !json_explicit) {
                    next.song_json = *rewrite_live_song_pack_json(next.song_json, rec_id, next.pack_id);
                }
                if (!req.skip_parser_hooks) {
                    (void)run_parser_ext_json("song", "live_transaction", rec_id, next.owner_mod_id, next.song_json);
                }
                next.song_json = *normalize_live_song_json(next.song_json, rec_id, next.pack_id);
                st.staged_songs[rec_id] = std::move(next);
            } else if (op.op == CatalogChangeOpKind::Remove) {
                st.staged_songs.erase(rec_id);
            }
        }
    }

    // Compute exact diff & build UndoRecord
    UndoRecord undo;
    undo.owner_mod_id = req.owner_mod_id;
    undo.previous_revision = st.base_revision;

    std::vector<LivePackSpec> packs_to_upsert;
    std::vector<std::string> packs_to_remove;
    std::vector<LiveSongSpec> songs_to_insert;
    std::vector<LiveSongSpec> songs_to_update;
    std::vector<std::string> songs_to_remove;

    for (const auto& [pid, pspec] : st.staged_packs) {
        auto oit = st.orig_packs.find(pid);
        if (oit == st.orig_packs.end()) {
            undo.prior_packs[pid] = std::nullopt;
            packs_to_upsert.push_back(pspec);
        } else if (!live_pack_equal(oit->second, pspec)) {
            undo.prior_packs[pid] = oit->second;
            packs_to_upsert.push_back(pspec);
        }
    }
    for (const auto& [pid, pspec] : st.orig_packs) {
        if (!st.staged_packs.contains(pid)) {
            undo.prior_packs[pid] = pspec;
            packs_to_remove.push_back(pid);
        }
    }
    for (const auto& [sid, sspec] : st.staged_songs) {
        auto oit = st.orig_songs.find(sid);
        if (oit == st.orig_songs.end()) {
            undo.prior_songs[sid] = std::nullopt;
            songs_to_insert.push_back(sspec);
        } else if (!live_song_equal(oit->second, sspec)) {
            undo.prior_songs[sid] = oit->second;
            songs_to_update.push_back(sspec);
        }
    }
    for (const auto& [sid, sspec] : st.orig_songs) {
        if (!st.staged_songs.contains(sid)) {
            undo.prior_songs[sid] = sspec;
            songs_to_remove.push_back(sid);
        }
    }

    if (undo.prior_packs.empty() && undo.prior_songs.empty()) {
        CatalogTransactionResult noop;
        noop.ok = true;
        noop.previous_revision = st.base_revision;
        noop.revision = st.base_revision;
        return noop;
    }

    auto rollback_partial = [&]() {
        // Restore prior packs first so songs can re-bind cleanly
        for (const auto& [pid, prior] : undo.prior_packs) {
            if (prior) {
                std::string ignored;
                (void)hot_register_pack_gl(*prior, &ignored);
            }
        }
        // Restore prior songs / remove newly inserted songs
        std::vector<std::string> inserted_sids;
        for (const auto& [sid, prior] : undo.prior_songs) {
            if (!prior) {
                inserted_sids.push_back(sid);
            } else {
                bool currently_active = false;
                {
                    std::lock_guard lock(data_mutex_);
                    currently_active = active_songs_.contains(sid);
                }
                std::string ignored;
                if (currently_active) (void)hot_update_song_gl(make_full_song_update(*prior), &ignored);
                else (void)hot_register_song_gl(*prior, &ignored);
            }
        }
        if (!inserted_sids.empty()) {
            (void)hot_unregister_songs_gl(inserted_sids);
        }
        // Remove newly inserted packs last
        for (const auto& [pid, prior] : undo.prior_packs) {
            if (!prior) {
                std::string ignored;
                (void)hot_unregister_pack_gl(req.owner_mod_id, pid, false, &ignored);
            }
        }
        std::lock_guard lock(data_mutex_);
        revision_ = st.base_revision;
    };

    // Phase 2: Commit in topological order (upsert packs -> insert/update songs -> remove songs -> remove packs)
    live_catalog_detail::ScopedLiveParserFlags suppress_reparse(/*skip_hooks=*/true, /*skip_notify=*/req.skip_parser_hooks);
    std::string commit_err;
    bool commit_ok = true;

    for (const auto& pspec : packs_to_upsert) {
        if (!hot_register_pack_gl(pspec, &commit_err)) {
            commit_ok = false;
            break;
        }
    }
    if (commit_ok && !songs_to_insert.empty()) {
        const auto batch = hot_register_songs_gl(songs_to_insert);
        if (!batch.failed.empty()) {
            commit_err = batch.failed.front().second;
            commit_ok = false;
        }
    }
    if (commit_ok) {
        for (const auto& sspec : songs_to_update) {
            if (!hot_update_song_gl(make_full_song_update(sspec), &commit_err)) {
                commit_ok = false;
                break;
            }
        }
    }
    if (commit_ok && !songs_to_remove.empty()) {
        const auto batch = hot_unregister_songs_gl(songs_to_remove);
        if (!batch.failed.empty()) {
            commit_err = batch.failed.front().second;
            commit_ok = false;
        }
    }
    if (commit_ok) {
        for (const auto& pid : packs_to_remove) {
            if (!hot_unregister_pack_gl(req.owner_mod_id, pid, false, &commit_err)) {
                commit_ok = false;
                break;
            }
        }
    }

    if (!commit_ok) {
        rollback_partial();
        CatalogTransactionResult failed;
        failed.ok = false;
        failed.rolled_back = true;
        failed.previous_revision = st.base_revision;
        failed.revision = st.base_revision;
        failed.error = commit_err.empty() ? "Transaction commit failed; state rolled back" : commit_err;
        add_issue(failed.issues, "commit_failed", "", "", "/", failed.error);
        return failed;
    }

    const uint64_t final_rev = st.base_revision + 1;
    undo.committed_revision = final_rev;
    {
        std::lock_guard lock(data_mutex_);
        revision_ = final_rev;
        undo_history_.push_back(undo);
        while (undo_history_.size() > kMaxUndoHistory) undo_history_.pop_front();
    }

    CatalogTransactionResult res;
    res.ok = true;
    res.previous_revision = st.base_revision;
    res.revision = final_rev;
    for (const auto& [pid, _] : undo.prior_packs) res.affected_pack_ids.push_back(pid);
    for (const auto& [sid, _] : undo.prior_songs) res.affected_song_ids.push_back(sid);
    notify_catalog_changed(CatalogInvalidation{
        .revision = final_rev,
        .song_ids = res.affected_song_ids,
        .pack_ids = res.affected_pack_ids,
        .metadata = true,
        .covers = !res.affected_pack_ids.empty(),
        .assets = true,
        .song_select = true,
    });
    return res;
}

CatalogTransactionResult LiveCatalogService::undo_changes_gl(std::string_view owner_mod_id,
                                                             std::optional<uint64_t> target_revision) {
    CatalogTransactionResult res;
    UndoRecord chosen;
    size_t chosen_idx = SIZE_MAX;
    uint64_t base_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        base_rev = revision_;
        for (size_t i = undo_history_.size(); i > 0; --i) {
            const auto& rec = undo_history_[i - 1];
            if (!owner_mod_id.empty() && rec.owner_mod_id != owner_mod_id) continue;
            if (target_revision && rec.committed_revision != *target_revision) continue;
            chosen = rec;
            chosen_idx = i - 1;
            break;
        }
        if (chosen_idx == SIZE_MAX) {
            res.ok = false;
            res.previous_revision = base_rev;
            res.revision = base_rev;
            res.error = target_revision
                            ? ("No undoable transaction found for revision " + std::to_string(*target_revision))
                            : "No undoable transaction available";
            add_issue(res.issues, "undo_not_found", "", "", "/", res.error);
            return res;
        }
        // Guard against undoing over another mod's subsequent ownership takeover
        for (const auto& [pid, _] : chosen.prior_packs) {
            if (auto pit = registered_packs_.find(pid); pit != registered_packs_.end() &&
                !owner_mod_id.empty() && !pit->second.owner_mod_id.empty() &&
                pit->second.owner_mod_id != owner_mod_id) {
                res.ok = false;
                res.conflict = true;
                res.previous_revision = base_rev;
                res.revision = base_rev;
                res.error = "Cannot undo: pack '" + pid + "' is now owned by another mod";
                add_issue(res.issues, "owner_mismatch", "pack", pid, "/", res.error);
                return res;
            }
        }
        for (const auto& [sid, _] : chosen.prior_songs) {
            if (auto sit = active_songs_.find(sid); sit != active_songs_.end() && sit->second &&
                !owner_mod_id.empty() && !sit->second->spec.owner_mod_id.empty() &&
                sit->second->spec.owner_mod_id != owner_mod_id) {
                res.ok = false;
                res.conflict = true;
                res.previous_revision = base_rev;
                res.revision = base_rev;
                res.error = "Cannot undo: song '" + sid + "' is now owned by another mod";
                add_issue(res.issues, "owner_mismatch", "song", sid, "/", res.error);
                return res;
            }
        }
    }

    // Apply inverse changes: restore packs -> restore songs -> remove inserted songs -> remove inserted packs
    live_catalog_detail::ScopedLiveParserFlags suppress_reparse(/*skip_hooks=*/true, /*skip_notify=*/false);
    std::string err;
    bool ok = true;
    for (const auto& [pid, prior] : chosen.prior_packs) {
        if (prior) {
            if (!hot_register_pack_gl(*prior, &err)) {
                ok = false;
                break;
            }
        }
    }
    std::vector<std::string> remove_sids;
    if (ok) {
        for (const auto& [sid, prior] : chosen.prior_songs) {
            if (!prior) {
                remove_sids.push_back(sid);
                continue;
            }
            bool exists = false;
            {
                std::lock_guard lock(data_mutex_);
                exists = active_songs_.contains(sid);
            }
            if (exists) {
                if (!hot_update_song_gl(make_full_song_update(*prior), &err)) {
                    ok = false;
                    break;
                }
            } else {
                if (!hot_register_song_gl(*prior, &err)) {
                    ok = false;
                    break;
                }
            }
        }
    }
    if (ok && !remove_sids.empty()) {
        const auto batch = hot_unregister_songs_gl(remove_sids);
        if (!batch.failed.empty()) {
            err = batch.failed.front().second;
            ok = false;
        }
    }
    if (ok) {
        for (const auto& [pid, prior] : chosen.prior_packs) {
            if (!prior) {
                if (!hot_unregister_pack_gl(chosen.owner_mod_id, pid, false, &err)) {
                    ok = false;
                    break;
                }
            }
        }
    }

    if (!ok) {
        res.ok = false;
        res.previous_revision = base_rev;
        res.revision = catalog_revision();
        res.error = err.empty() ? "Undo failed" : err;
        add_issue(res.issues, "undo_failed", "", "", "/", res.error);
        return res;
    }

    const uint64_t final_rev = base_rev + 1;
    {
        std::lock_guard lock(data_mutex_);
        revision_ = final_rev;
        if (chosen_idx < undo_history_.size() &&
            undo_history_[chosen_idx].committed_revision == chosen.committed_revision) {
            undo_history_.erase(undo_history_.begin() + static_cast<ptrdiff_t>(chosen_idx));
        }
    }

    res.ok = true;
    res.previous_revision = base_rev;
    res.revision = final_rev;
    for (const auto& [pid, _] : chosen.prior_packs) res.affected_pack_ids.push_back(pid);
    for (const auto& [sid, _] : chosen.prior_songs) res.affected_song_ids.push_back(sid);
    notify_catalog_changed(CatalogInvalidation{
        .revision = final_rev,
        .song_ids = res.affected_song_ids,
        .pack_ids = res.affected_pack_ids,
        .metadata = true,
        .covers = !res.affected_pack_ids.empty(),
        .assets = true,
        .song_select = true,
    });
    return res;
}

} // namespace ark::runtime
