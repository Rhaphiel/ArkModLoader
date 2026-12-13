/**
 * Standalone Extended Modes Extension — Course Mode Engine & Presentation Overlay.
 */

#include "modes_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace ark_modes_ext {
namespace {

std::string storage_key_for_course(std::string_view course_id) {
    return "course." + std::string(course_id);
}

} // namespace

void StandaloneModesExtension::attach_course_scene(void* scene_ptr, uint64_t root_handle) {
    std::lock_guard lock(mutex_);
    active_course_scene_ = scene_ptr;
    active_course_root_ = root_handle;
    if (selected_course_id_.empty() && !courses_.empty()) {
        selected_course_id_ = courses_.begin()->first;
    }
}

void StandaloneModesExtension::detach_course_scene(void* scene_ptr) {
    std::vector<uint64_t> nodes;
    std::vector<std::pair<uint64_t, bool>> restore_native;
    {
        std::lock_guard lock(mutex_);
        if (scene_ptr && active_course_scene_ != scene_ptr) return;
        active_course_scene_ = nullptr;
        active_course_root_ = kInvalidNodeHandle;
        nodes.swap(overlay_nodes_);
        restore_native.swap(hidden_native_children_);
        presentation_ = {};
        presentation_owner_mod_.clear();
    }
    teardown_overlay_handles(std::move(nodes), std::move(restore_native));
}

bool StandaloneModesExtension::is_course_scene_active() const {
    std::lock_guard lock(mutex_);
    return active_course_scene_ != nullptr && active_course_root_ != kInvalidNodeHandle;
}

uint64_t StandaloneModesExtension::active_course_root() const {
    std::lock_guard lock(mutex_);
    return active_course_root_;
}

bool StandaloneModesExtension::select_course(std::string_view course_id) {
    std::lock_guard lock(mutex_);
    if (!courses_.contains(std::string(course_id))) return false;
    selected_course_id_ = std::string(course_id);
    presentation_.selected_course_id = selected_course_id_;
    return true;
}

std::string StandaloneModesExtension::selected_course_id() const {
    std::lock_guard lock(mutex_);
    return selected_course_id_;
}

void StandaloneModesExtension::teardown_overlay_handles(
    std::vector<uint64_t> nodes,
    std::vector<std::pair<uint64_t, bool>> restore_native) {
    if (!ui_tree_) return;
    for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
        if (*it != kInvalidNodeHandle && ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(*it)) {
            if (ui_tree_->remove_handle_node) (void)ui_tree_->remove_handle_node(*it);
        }
    }
    for (const auto& [child, was_visible] : restore_native) {
        if (child != kInvalidNodeHandle && ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(child)) {
            if (ui_tree_->set_handle_visible) (void)ui_tree_->set_handle_visible(child, was_visible);
        }
    }
}

bool StandaloneModesExtension::set_native_course_ui_hidden(bool hidden) {
    if (!ui_tree_ || !ui_tree_->is_handle_valid || !ui_tree_->set_handle_visible) return false;
    uint64_t root = kInvalidNodeHandle;
    std::unordered_set<uint64_t> managed;
    std::vector<std::pair<uint64_t, bool>> to_restore;
    {
        std::lock_guard lock(mutex_);
        if (active_course_root_ == kInvalidNodeHandle) return false;
        root = active_course_root_;
        managed.insert(overlay_nodes_.begin(), overlay_nodes_.end());
        if (!hidden) {
            to_restore.swap(hidden_native_children_);
            presentation_.native_ui_hidden = false;
        }
    }

    if (!hidden) {
        for (const auto& [child, was_visible] : to_restore) {
            if (ui_tree_->is_handle_valid(child)) (void)ui_tree_->set_handle_visible(child, was_visible);
        }
        return true;
    }

    std::vector<uint64_t> children;
    if (ui_tree_->get_handle_children) {
        const size_t n = ui_tree_->get_handle_children(root, nullptr, 0);
        if (n > 0) {
            children.resize(n);
            const size_t got = ui_tree_->get_handle_children(root, children.data(), children.size());
            children.resize(std::min(got, children.size()));
        }
    }
    std::vector<std::pair<uint64_t, bool>> newly_hidden;
    for (const auto child : children) {
        if (child == kInvalidNodeHandle || managed.contains(child)) continue;
        bool was_vis = true;
        if (ui_tree_->is_handle_visible) (void)ui_tree_->is_handle_visible(child, &was_vis);
        newly_hidden.emplace_back(child, was_vis);
        (void)ui_tree_->set_handle_visible(child, false);
    }

    std::lock_guard lock(mutex_);
    if (hidden_native_children_.empty()) {
        hidden_native_children_ = std::move(newly_hidden);
    }
    presentation_.native_ui_hidden = true;
    return true;
}

void StandaloneModesExtension::clear_course_overlay() {
    std::vector<uint64_t> nodes;
    std::vector<std::pair<uint64_t, bool>> restore_native;
    {
        std::lock_guard lock(mutex_);
        nodes.swap(overlay_nodes_);
        restore_native.swap(hidden_native_children_);
        presentation_ = {};
        presentation_owner_mod_.clear();
    }
    teardown_overlay_handles(std::move(nodes), std::move(restore_native));
}

bool StandaloneModesExtension::render_course_overlay(std::string_view owner_mod_id,
                                                     const CoursePresentationOptions& opts,
                                                     std::string* out_error) {
    if (!ui_tree_ || !ui_tree_->create_draw_node || !ui_tree_->draw_solid_rect ||
        !ui_tree_->draw_rect || !ui_tree_->create_label || !ui_tree_->set_handle_position) {
        return fail(out_error, "Course presentation requires CocosBridge");
    }
    if (owner_mod_id.empty()) return fail(out_error, "owner_mod_id required");

    uint64_t scene_root = kInvalidNodeHandle;
    std::vector<CourseSpec> ordered;
    std::vector<CourseProgressRecord> progress_list;
    std::string sel_id;
    size_t active_mod_cnt = 0;
    {
        std::lock_guard lock(mutex_);
        if (active_course_root_ == kInvalidNodeHandle) {
            return fail(out_error, "CourseSelectScene is not active");
        }
        scene_root = active_course_root_;
        sel_id = selected_course_id_;
        ordered.reserve(courses_.size());
        for (const auto& [_, spec] : courses_) ordered.push_back(spec);
        std::sort(ordered.begin(), ordered.end(), [](const CourseSpec& a, const CourseSpec& b) {
            if (a.tier != b.tier) return a.tier < b.tier;
            return a.id < b.id;
        });
        progress_list.reserve(ordered.size());
        for (const auto& c : ordered) {
            progress_list.push_back(load_progress_locked(c.id));
        }
        for (const auto& [_, st] : modifiers_) {
            if (st.enabled) ++active_mod_cnt;
        }
    }

    clear_course_overlay();

    ArkUiVisibleRect vr{0.0f, 0.0f, 1280.0f, 720.0f};
    if (ui_tree_->get_visible_rect) (void)ui_tree_->get_visible_rect(&vr);
    const float panel_w = std::clamp(std::isfinite(opts.width) ? opts.width : 840.0f,
                                     360.0f, std::max(360.0f, vr.width - 64.0f));
    const float panel_h = std::clamp(std::isfinite(opts.height) ? opts.height : 480.0f,
                                     240.0f, std::max(240.0f, vr.height - 64.0f));
    const float panel_x = vr.origin_x + (vr.width - panel_w) * 0.5f;
    const float panel_y = vr.origin_y + (vr.height - panel_h) * 0.5f;

    const std::string owner_str(owner_mod_id);
    const uint64_t canvas = ui_tree_->create_draw_node(owner_str.c_str(), scene_root, opts.z_order);
    if (canvas == kInvalidNodeHandle) {
        return fail(out_error, "failed to create CourseSelect overlay DrawNode");
    }

    std::vector<uint64_t> created;
    created.push_back(canvas);

    (void)ui_tree_->draw_solid_rect(canvas, panel_x, panel_y, panel_w, panel_h, 14, 18, 32, 224);
    (void)ui_tree_->draw_rect(canvas, panel_x, panel_y, panel_w, panel_h, 2.0f, 120, 210, 255, 210);

    {
        std::ostringstream hdr;
        hdr << "OFFLINE CUSTOM COURSES (" << ordered.size() << ")  |  ACTIVE MODIFIERS: " << active_mod_cnt;
        const std::string hdr_str = hdr.str();
        const auto lbl = ui_tree_->create_label(owner_str.c_str(), canvas, hdr_str.c_str(), 0.68f, 2);
        if (lbl != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(lbl, panel_x + panel_w * 0.5f, panel_y + panel_h - 32.0f);
            created.push_back(lbl);
        }
    }

    const int32_t max_cards = std::clamp(opts.max_visible_cards, 1, 10);
    const size_t show_cnt = std::min(ordered.size(), static_cast<size_t>(max_cards));
    const float card_h = 56.0f;
    const float card_gap = 10.0f;
    const float card_w = panel_w - 44.0f;
    const float start_y = panel_y + panel_h - 72.0f - card_h;

    for (size_t i = 0; i < show_cnt; ++i) {
        const auto& c = ordered[i];
        const auto& pr = progress_list[i];
        const float cx = panel_x + 22.0f;
        const float cy = start_y - static_cast<float>(i) * (card_h + card_gap);
        const bool is_sel = (!sel_id.empty() && sel_id == c.id);
        const uint8_t fr = pr.cleared ? 24 : (is_sel ? 42 : 24);
        const uint8_t fg = pr.cleared ? 66 : (is_sel ? 54 : 28);
        const uint8_t fb = pr.cleared ? 78 : (is_sel ? 96 : 46);
        const uint8_t fa = pr.cleared ? 225 : (is_sel ? 235 : 215);
        const uint8_t br = is_sel ? 255 : (pr.cleared ? 90 : 95);
        const uint8_t bg = is_sel ? 220 : (pr.cleared ? 235 : 110);
        const uint8_t bb = is_sel ? 95 : (pr.cleared ? 220 : 145);
        const uint8_t ba = is_sel ? 255 : (pr.cleared ? 225 : 180);

        (void)ui_tree_->draw_solid_rect(canvas, cx, cy, card_w, card_h, fr, fg, fb, fa);
        (void)ui_tree_->draw_rect(canvas, cx, cy, card_w, card_h, is_sel ? 2.5f : 1.5f, br, bg, bb, ba);

        std::ostringstream line;
        line << "[T" << c.tier << "] " << (c.title.empty() ? c.id : c.title)
             << " (" << c.stages.size() << " stages, " << gauge_mode_name(c.gauge_mode) << ")";
        if (pr.cleared) {
            line << "  CLEAR " << pr.best_grade << " " << pr.best_total_score;
        } else if (!c.badge_label.empty()) {
            line << "  [" << c.badge_label << "]";
        }
        const std::string line_str = line.str();
        const auto clbl = ui_tree_->create_label(owner_str.c_str(), canvas, line_str.c_str(), 0.56f, 2);
        if (clbl != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(clbl, cx + card_w * 0.5f, cy + card_h * 0.5f);
            created.push_back(clbl);
        }
    }

    {
        std::lock_guard lock(mutex_);
        overlay_nodes_ = std::move(created);
        presentation_owner_mod_ = owner_str;
        presentation_.active = true;
        presentation_.visible_course_count = show_cnt;
        presentation_.selected_course_id = sel_id;
        presentation_.root_node = canvas;
    }

    if (opts.hide_native_ui) {
        (void)set_native_course_ui_hidden(true);
    }
    return true;
}

CoursePresentationState StandaloneModesExtension::presentation_state() const {
    std::lock_guard lock(mutex_);
    return presentation_;
}

// ============================================================================
// Custom Course / Medley Registry & State Machine
// ============================================================================

bool StandaloneModesExtension::register_course(CourseSpec spec, std::string* out_error) {
    if (!is_safe_id(spec.id)) return fail(out_error, "invalid course id");
    if (spec.owner_mod_id.empty()) return fail(out_error, "course owner_mod_id is required");
    if (spec.id.starts_with("ark:")) return fail(out_error, "course id cannot use reserved 'ark:' namespace");
    if (spec.stages.empty() || spec.stages.size() > 16) return fail(out_error, "course must define between 1 and 16 stages");
    if (!std::isfinite(spec.initial_hp) || spec.initial_hp <= 0.0f || spec.initial_hp > 100.0f) {
        return fail(out_error, "course initial_hp must be finite in (0, 100]");
    }
    if (!std::isfinite(spec.min_hp_clear) || spec.min_hp_clear < 0.0f || spec.min_hp_clear > 100.0f) {
        return fail(out_error, "course min_hp_clear must be finite in [0, 100]");
    }
    for (const auto& st : spec.stages) {
        if (st.song_id.empty() && st.random_pool.empty()) {
            return fail(out_error, "every course stage requires song_id or non-empty random_pool");
        }
        if (st.scroll_speed_override &&
            (!std::isfinite(*st.scroll_speed_override) || *st.scroll_speed_override <= 0.0f ||
             *st.scroll_speed_override > 10.0f)) {
            return fail(out_error, "course stage scroll_speed_override must be finite in (0, 10]");
        }
        for (const auto& pe : st.random_pool) {
            if (pe.song_id.empty()) return fail(out_error, "course random_pool entry missing song_id");
        }
    }

    const std::string cid = spec.id;
    const std::string owner = spec.owner_mod_id;
    const std::string title = spec.title.empty() ? spec.id : spec.title;
    {
        std::lock_guard lock(mutex_);
        if (auto it = courses_.find(cid); it != courses_.end() && it->second.owner_mod_id != owner) {
            return fail(out_error, "course id already registered by another mod");
        }
        courses_.insert_or_assign(cid, std::move(spec));
        if (selected_course_id_.empty()) selected_course_id_ = cid;
    }

    if (services_ && services_->registry_register_descriptor) {
        const std::string qid = (cid.find(':') != std::string::npos) ? cid : (owner + ":" + cid);
        ArkRegistryDescriptorSpec desc{};
        desc.base_id = "ark:course";
        desc.description = title.c_str();
        desc.access_tier = kAccessTierOfflineNotSaved;
        (void)services_->registry_register_descriptor(owner.c_str(), "course", qid.c_str(),
                                                      &desc, true, nullptr, 0);
    }
    return true;
}

bool StandaloneModesExtension::unregister_course(std::string_view owner_mod_id, std::string_view course_id) {
    bool removed = false;
    bool abort_active = false;
    std::string reg_id;
    {
        std::lock_guard lock(mutex_);
        auto it = courses_.find(std::string(course_id));
        if (it == courses_.end()) return false;
        if (!owner_mod_id.empty() && it->second.owner_mod_id != owner_mod_id) return false;
        reg_id = (it->first.find(':') != std::string::npos)
            ? it->first
            : (it->second.owner_mod_id + ":" + it->first);
        courses_.erase(it);
        if (selected_course_id_ == course_id) {
            selected_course_id_ = courses_.empty() ? std::string{} : courses_.begin()->first;
        }
        if (active_run_ && active_run_->active && active_run_->course_id == course_id) {
            abort_active = true;
        }
        removed = true;
    }
    if (abort_active) (void)abort_course("course_unregistered");
    if (removed && services_ && services_->registry_unregister_descriptor && !reg_id.empty()) {
        const std::string owner_str(owner_mod_id);
        (void)services_->registry_unregister_descriptor("course", reg_id.c_str(), owner_str.c_str());
    }
    return removed;
}

std::vector<CourseSpec> StandaloneModesExtension::list_courses() const {
    std::lock_guard lock(mutex_);
    std::vector<CourseSpec> out;
    out.reserve(courses_.size());
    for (const auto& [_, spec] : courses_) out.push_back(spec);
    std::sort(out.begin(), out.end(), [](const CourseSpec& a, const CourseSpec& b) {
        if (a.tier != b.tier) return a.tier < b.tier;
        return a.id < b.id;
    });
    return out;
}

std::optional<CourseSpec> StandaloneModesExtension::get_course(std::string_view course_id) const {
    std::lock_guard lock(mutex_);
    auto it = courses_.find(std::string(course_id));
    if (it == courses_.end()) return std::nullopt;
    return it->second;
}

std::optional<std::string> StandaloneModesExtension::storage_get_str(std::string_view bucket,
                                                                     std::string_view key) const {
    if (!services_ || !services_->storage_get_string) return std::nullopt;
    const std::string b(bucket);
    const std::string k(key);
    size_t len = 0;
    char stack_buf[512]{};
    if (!services_->storage_get_string(b.c_str(), k.c_str(), stack_buf, sizeof(stack_buf), &len)) {
        return std::nullopt;
    }
    if (len < sizeof(stack_buf)) return std::string(stack_buf, len);
    std::string out(len + 1, '\0');
    size_t len2 = 0;
    if (!services_->storage_get_string(b.c_str(), k.c_str(), out.data(), out.size(), &len2)) {
        return std::nullopt;
    }
    out.resize(std::min(len2, out.size() - 1));
    return out;
}

CourseProgressRecord StandaloneModesExtension::load_progress_locked(std::string_view course_id) const {
    CourseProgressRecord rec;
    rec.course_id = std::string(course_id);
    const auto raw = storage_get_str("ark.modes_courses", storage_key_for_course(course_id));
    if (!raw || raw->empty()) return rec;

    std::vector<std::string> parts;
    std::string cur;
    for (char c : *raw) {
        if (c == '|') {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    parts.push_back(cur);
    if (parts.size() >= 7) {
        rec.cleared = (parts[0] == "1");
        rec.attempts = parse_i32(parts[1], 0);
        rec.best_total_score = parse_i32(parts[2], 0);
        rec.best_remaining_hp = parse_finite_float(parts[3], 0.0f);
        rec.best_grade = parts[4];
        rec.badge_earned = parts[5];
        rec.last_played_at = static_cast<int64_t>(std::strtoll(parts[6].c_str(), nullptr, 10));
    }
    return rec;
}

bool StandaloneModesExtension::save_progress_locked(const CourseProgressRecord& rec) const {
    if (!services_ || !services_->storage_set_string || !services_->storage_save) return false;
    auto clean_pipe = [](std::string s) {
        for (char& c : s) {
            if (c == '|' || c == '\n' || c == '\r') c = '_';
        }
        return s;
    };
    std::ostringstream oss;
    oss << (rec.cleared ? "1" : "0") << "|"
        << rec.attempts << "|"
        << rec.best_total_score << "|"
        << std::fixed << std::setprecision(2) << rec.best_remaining_hp << "|"
        << clean_pipe(rec.best_grade) << "|"
        << clean_pipe(rec.badge_earned) << "|"
        << rec.last_played_at;
    const std::string key = storage_key_for_course(rec.course_id);
    const std::string val = oss.str();
    (void)services_->storage_set_string("ark.modes_courses", key.c_str(), val.c_str());
    return services_->storage_save("ark.modes_courses");
}

std::optional<CourseProgressRecord> StandaloneModesExtension::get_course_progress(std::string_view course_id) const {
    std::lock_guard lock(mutex_);
    if (!courses_.contains(std::string(course_id))) return std::nullopt;
    return load_progress_locked(course_id);
}

bool StandaloneModesExtension::reset_course_progress(std::string_view owner_mod_id,
                                                     std::string_view course_id,
                                                     std::string* out_error) {
    std::lock_guard lock(mutex_);
    auto it = courses_.find(std::string(course_id));
    if (it == courses_.end()) return fail(out_error, "unknown course id");
    if (!owner_mod_id.empty() && it->second.owner_mod_id != owner_mod_id) {
        return fail(out_error, "only the owning mod may reset this course's progress");
    }
    if (services_ && services_->storage_remove_key && services_->storage_save) {
        const std::string key = storage_key_for_course(course_id);
        (void)services_->storage_remove_key("ark.modes_courses", key.c_str());
        (void)services_->storage_save("ark.modes_courses");
    }
    return true;
}

std::vector<ResolvedCourseStage> StandaloneModesExtension::resolve_course_stages(
    const CourseSpec& spec, uint64_t seed) const {
    uint64_t rng = (seed != 0) ? seed : hash_fnv1a64(spec.id);
    std::unordered_set<std::string> used_songs;
    std::vector<ResolvedCourseStage> out;
    out.reserve(spec.stages.size());

    for (const auto& st : spec.stages) {
        ResolvedCourseStage rs;
        rs.title_override = st.title_override;
        rs.scroll_speed_override = st.scroll_speed_override;
        rs.aff_override = st.aff_override;

        if (!st.random_pool.empty()) {
            std::vector<const CoursePoolEntry*> fresh;
            fresh.reserve(st.random_pool.size());
            for (const auto& pe : st.random_pool) {
                if (!used_songs.contains(pe.song_id)) fresh.push_back(&pe);
            }
            if (!fresh.empty()) {
                const size_t idx = static_cast<size_t>(splitmix64(rng) % fresh.size());
                rs.song_id = fresh[idx]->song_id;
                rs.difficulty = fresh[idx]->difficulty;
            } else {
                const size_t idx = static_cast<size_t>(splitmix64(rng) % st.random_pool.size());
                rs.song_id = st.random_pool[idx].song_id;
                rs.difficulty = st.random_pool[idx].difficulty;
            }
        } else {
            rs.song_id = st.song_id;
            rs.difficulty = st.difficulty;
        }
        used_songs.insert(rs.song_id);
        out.push_back(std::move(rs));
    }
    return out;
}

bool StandaloneModesExtension::launch_stage_unlocked(const ResolvedCourseStage& stage,
                                                     const ActiveCourseRun& run,
                                                     std::string* out_error) {
    if (gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:custom_course");
    }
    if (!gameplay_ || !gameplay_->launch_song_ex) return true;

    std::string title;
    if (!stage.title_override.empty()) {
        title = stage.title_override;
    } else if (!run.title.empty()) {
        title = run.title + " [" + std::to_string(run.stage_index + 1) + "/" +
                std::to_string(run.resolved_stages.size()) + "]";
    }

    ArkPlayLaunchOptions opts{};
    opts.game_mode = 0;
    if (stage.scroll_speed_override) {
        opts.has_scroll_speed = 1;
        opts.scroll_speed = *stage.scroll_speed_override;
    }
    opts.aff_override = stage.aff_override.empty() ? nullptr : stage.aff_override.c_str();
    opts.title_override = title.empty() ? nullptr : title.c_str();

    char err_buf[256]{};
    if (!gameplay_->launch_song_ex(stage.song_id.c_str(), stage.difficulty, &opts, err_buf, sizeof(err_buf))) {
        return fail(out_error, err_buf[0] ? std::string_view(err_buf) : "failed to launch course stage song");
    }
    return true;
}

bool StandaloneModesExtension::start_course(std::string_view course_id,
                                            uint64_t seed,
                                            bool auto_launch_stage,
                                            std::string* out_error) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        return fail(out_error, "custom courses require ARK_SANDBOX_OFFLINE");
    }

    ActiveCourseRun run_copy;
    ResolvedCourseStage first_stage;
    {
        std::lock_guard lock(mutex_);
        auto it = courses_.find(std::string(course_id));
        if (it == courses_.end()) return fail(out_error, "unknown custom course id");
        if (active_run_ && active_run_->active) return fail(out_error, "another custom course run is already active");

        const CourseSpec& spec = it->second;
        ActiveCourseRun run;
        run.active = true;
        run.run_id = next_run_id_++;
        run.seed = (seed != 0) ? seed : hash_fnv1a64(spec.id);
        run.course_id = spec.id;
        run.owner_mod_id = spec.owner_mod_id;
        run.title = spec.title.empty() ? spec.id : spec.title;
        run.badge_label = spec.badge_label;
        run.gauge_mode = spec.gauge_mode;
        run.carryover_hp = spec.carryover_hp;
        run.initial_hp = spec.initial_hp;
        run.min_hp_clear = spec.min_hp_clear;
        run.min_total_score = spec.min_total_score;
        run.stage_index = 0;
        run.current_hp = spec.initial_hp;
        run.resolved_stages = resolve_course_stages(spec, run.seed);
        if (run.resolved_stages.empty()) return fail(out_error, "course resolved to zero stages");
        first_stage = run.resolved_stages[0];
        active_run_ = run;
        run_copy = std::move(run);
    }

    if (gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:custom_course");
    }

    if (auto_launch_stage) {
        std::string launch_err;
        if (!launch_stage_unlocked(first_stage, run_copy, &launch_err)) {
            std::lock_guard lock(mutex_);
            if (active_run_ && active_run_->run_id == run_copy.run_id) {
                active_run_.reset();
            }
            return fail(out_error, launch_err);
        }
    }

    notify_course_event("course_started", run_copy);
    return true;
}

bool StandaloneModesExtension::advance_next_stage(std::string* out_error) {
    ActiveCourseRun run_copy;
    ResolvedCourseStage next_stage;
    {
        std::lock_guard lock(mutex_);
        if (!active_run_ || !active_run_->active || !active_run_->awaiting_next_stage) {
            return fail(out_error, "no pending next course stage to launch");
        }
        if (active_run_->stage_index < 0 ||
            static_cast<size_t>(active_run_->stage_index) >= active_run_->resolved_stages.size()) {
            return fail(out_error, "course stage index out of range");
        }
        active_run_->awaiting_next_stage = false;
        next_stage = active_run_->resolved_stages[static_cast<size_t>(active_run_->stage_index)];
        run_copy = *active_run_;
    }

    std::string launch_err;
    if (!launch_stage_unlocked(next_stage, run_copy, &launch_err)) {
        std::lock_guard lock(mutex_);
        if (active_run_ && active_run_->run_id == run_copy.run_id) {
            active_run_->awaiting_next_stage = true;
        }
        return fail(out_error, launch_err);
    }

    notify_course_event("stage_launched", run_copy);
    return true;
}

bool StandaloneModesExtension::abort_course(std::string_view) {
    ActiveCourseRun ended;
    {
        std::lock_guard lock(mutex_);
        if (!active_run_ || !active_run_->active) return false;
        active_run_->active = false;
        active_run_->failed = true;
        active_run_->awaiting_next_stage = false;
        active_run_->active_root = kInvalidNodeHandle;
        ended = *active_run_;
        last_run_ = ended;
        active_run_.reset();
    }
    notify_course_event("course_aborted", ended);
    return true;
}

std::optional<ActiveCourseRun> StandaloneModesExtension::active_course_run() const {
    std::lock_guard lock(mutex_);
    if (!active_run_ || !active_run_->active) return std::nullopt;
    return active_run_;
}

std::optional<ActiveCourseRun> StandaloneModesExtension::last_course_run() const {
    std::lock_guard lock(mutex_);
    return last_run_;
}

// ============================================================================
// Composable Modifier Registry
// ============================================================================

void StandaloneModesExtension::on_gameplay_enter(uint64_t root, std::string_view song_id, int32_t difficulty) {
    // Always clear any prior gameplay modifier registrations before entering a new GameScene
    // (e.g. practice relaunch / retry where a new GameScene enters before the previous exits),
    // preventing leaked NotePipeline render transforms or ChartPipeline opacity hooks.
    clear_builtin_gameplay_modifiers();

    std::vector<ModifierState> active_mods;
    bool course_bound = false;
    float apply_hp = -1.0f;
    {
        std::lock_guard lock(mutex_);
        gameplay_active_ = true;
        active_gameplay_root_ = root;
        if (replay_modifiers_) {
            active_mods = *replay_modifiers_;
        } else {
            for (const auto& [_, st] : modifiers_) {
                if (st.enabled) active_mods.push_back(st);
            }
        }
        if (active_run_ && active_run_->active &&
            active_run_->stage_index >= 0 &&
            static_cast<size_t>(active_run_->stage_index) < active_run_->resolved_stages.size()) {
            const auto& st = active_run_->resolved_stages[static_cast<size_t>(active_run_->stage_index)];
            if (st.song_id == song_id && st.difficulty == difficulty) {
                active_run_->active_root = root;
                active_run_->awaiting_next_stage = false;
                course_bound = true;
                if (active_run_->carryover_hp) apply_hp = active_run_->current_hp;
            }
        }
    }

    if (course_bound && gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:custom_course");
    }
    if (course_bound && apply_hp >= 0.0f && gameplay_ && gameplay_->get_gameplay_snapshot && gameplay_->set_hp) {
        ArkGameplaySnapshot snap{};
        if (gameplay_->get_gameplay_snapshot(&snap) && snap.active) {
            (void)gameplay_->set_hp(apply_hp);
        }
    }
    if (!active_mods.empty()) {
        apply_builtin_gameplay_modifiers(active_mods);
    }
}

void StandaloneModesExtension::on_gameplay_exit(uint64_t root, const PlayResultInfo* result) {
    bool is_current_scene = false;
    {
        std::lock_guard lock(mutex_);
        is_current_scene =
            (active_gameplay_root_ == kInvalidNodeHandle ||
             root == kInvalidNodeHandle ||
             active_gameplay_root_ == root);
        if (is_current_scene) {
            gameplay_active_ = false;
            active_gameplay_root_ = kInvalidNodeHandle;
        }
    }
    if (is_current_scene) {
        clear_builtin_gameplay_modifiers();
    }

    std::optional<std::pair<std::string, ActiveCourseRun>> event_to_emit;
    {
        std::lock_guard lock(mutex_);
        if (active_run_ && active_run_->active &&
            active_run_->active_root != kInvalidNodeHandle &&
            active_run_->active_root == root) {
            active_run_->active_root = kInvalidNodeHandle;
            if (!result) {
                active_run_->active = false;
                active_run_->failed = true;
                active_run_->awaiting_next_stage = false;
                auto prog = load_progress_locked(active_run_->course_id);
                prog.attempts += 1;
                prog.last_played_at = now_unix_sec();
                (void)save_progress_locked(prog);
                last_run_ = *active_run_;
                event_to_emit = std::make_pair(std::string("course_failed"), *active_run_);
                active_run_.reset();
            } else {
                const int32_t st_idx = active_run_->stage_index;
                CourseStageResult sr;
                sr.stage_index = st_idx;
                sr.song_id = result->song_id;
                sr.difficulty = result->difficulty;
                sr.score = result->score;
                sr.hp = std::clamp(std::isfinite(result->hp) ? result->hp : 0.0f, 0.0f, 100.0f);
                sr.max_combo = result->combo;
                sr.max_pure = result->max_pure;
                sr.pure = result->pure;
                sr.far = result->far;
                sr.lost = result->lost;

                const bool stage_survived = (active_run_->gauge_mode == ARK_COURSE_GAUGE_NORMAL)
                    ? (sr.hp >= 70.0f && result->cleared)
                    : (sr.hp > 0.0f && !result->track_lost);
                sr.cleared = stage_survived;

                active_run_->stage_results.push_back(sr);
                active_run_->total_score += sr.score;
                active_run_->max_combo = std::max(active_run_->max_combo, sr.max_combo);
                active_run_->total_max_pure += sr.max_pure;
                active_run_->total_pure += sr.pure;
                active_run_->total_far += sr.far;
                active_run_->total_lost += sr.lost;
                active_run_->current_hp = sr.hp;

                const size_t total_stages = active_run_->resolved_stages.size();
                if (!stage_survived) {
                    active_run_->active = false;
                    active_run_->failed = true;
                    active_run_->completed = false;
                    active_run_->grade = compute_course_grade(
                        active_run_->total_score, static_cast<int32_t>(total_stages));
                    auto prog = load_progress_locked(active_run_->course_id);
                    prog.attempts += 1;
                    prog.last_played_at = now_unix_sec();
                    (void)save_progress_locked(prog);
                    last_run_ = *active_run_;
                    event_to_emit = std::make_pair(std::string("course_failed"), *active_run_);
                    active_run_.reset();
                } else if (static_cast<size_t>(st_idx + 1) < total_stages) {
                    active_run_->stage_index = st_idx + 1;
                    active_run_->awaiting_next_stage = true;
                    event_to_emit = std::make_pair(std::string("stage_cleared"), *active_run_);
                } else {
                    const bool passed_final =
                        (active_run_->current_hp >= active_run_->min_hp_clear) &&
                        (active_run_->total_score >= active_run_->min_total_score);
                    active_run_->active = false;
                    active_run_->completed = passed_final;
                    active_run_->failed = !passed_final;
                    active_run_->awaiting_next_stage = false;
                    active_run_->grade = compute_course_grade(
                        active_run_->total_score, static_cast<int32_t>(total_stages));

                    auto prog = load_progress_locked(active_run_->course_id);
                    prog.attempts += 1;
                    prog.last_played_at = now_unix_sec();
                    if (passed_final) {
                        prog.cleared = true;
                        if (active_run_->total_score >= prog.best_total_score) {
                            prog.best_total_score = active_run_->total_score;
                            prog.best_grade = active_run_->grade;
                        }
                        if (active_run_->current_hp > prog.best_remaining_hp) {
                            prog.best_remaining_hp = active_run_->current_hp;
                        }
                        if (!active_run_->badge_label.empty()) {
                            prog.badge_earned = active_run_->badge_label;
                        }
                    }
                    (void)save_progress_locked(prog);
                    last_run_ = *active_run_;
                    event_to_emit = std::make_pair(
                        std::string(passed_final ? "course_cleared" : "course_failed"),
                        *active_run_);
                    active_run_.reset();
                }
            }
        }
    }

    if (event_to_emit) {
        notify_course_event(event_to_emit->first, event_to_emit->second);
    }
}

// ============================================================================
// Lua Callback Listeners & Mod Teardown
// ============================================================================

} // namespace ark_modes_ext
