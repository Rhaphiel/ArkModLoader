/**
 * Standalone Story Extension — Route/Act/Entry Graph, Overlay UI & Playback Engine.
 */

#include "story_engine.hpp"

#include <algorithm>
#include <array>
#include <sstream>
#include <utility>

namespace ark_story_ext {
namespace {

void on_overlay_button_click_trampoline(void* user_data) {
    auto* act = static_cast<ButtonAction*>(user_data);
    if (!act || !act->fn) return;
    auto fn_copy = act->fn;
    fn_copy();
}

} // namespace

uint64_t StandaloneStoryExtension::add_overlay_button(
    uint64_t parent, float x, float y, float width, float height, int32_t z,
    std::function<void()> action,
    std::vector<std::unique_ptr<ButtonAction>>& action_store) {
    if (!ui_tree_ || !ui_tree_->create_native_button_handle) return kInvalidNodeHandle;
    auto holder = std::make_unique<ButtonAction>();
    holder->fn = std::move(action);
    ButtonAction* raw_ptr = holder.get();
    const uint64_t button = ui_tree_->create_native_button_handle(
        kStoryOverlayOwner, parent,
        "img/1080/ark_mod_manager/btn_primary.png",
        "img/1080/ark_mod_manager/btn_primary_pressed.png",
        z, &on_overlay_button_click_trampoline, raw_ptr);
    if (button != kInvalidNodeHandle) {
        action_store.push_back(std::move(holder));
        if (ui_tree_->size_handle_sprite) (void)ui_tree_->size_handle_sprite(button, width, height);
        if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(button, x, y);
    }
    return button;
}

void StandaloneStoryExtension::clear_browser_custom_overlay() {
    if (ui_tree_ && ui_tree_->remove_handle_node) {
        for (const uint64_t h : browser_overlay_nodes_) {
            (void)ui_tree_->remove_handle_node(h);
        }
    }
    browser_overlay_nodes_.clear();
    browser_btn_actions_.clear();
}

void StandaloneStoryExtension::render_browser_custom_overlay() {
    clear_browser_custom_overlay();
    if (!ui_tree_ || !ui_tree_->create_label || !ui_tree_->set_handle_position || playback_state().active) return;
    const uint64_t root = browser_root_handle();
    if (root == kInvalidNodeHandle) return;

    struct BrowserRow { std::string label; std::string entry_id; };
    std::vector<BrowserRow> rows;
    for (const auto& route : list_routes()) {
        for (const auto& act : list_acts(route.id)) {
            for (const auto& entry : list_entries(act.id)) {
                const std::string title = entry.title.empty() ? entry.id : entry.title;
                const std::string chapter = act.title.empty() ? act.id : act.title;
                rows.push_back({chapter + " / " + title, entry.id});
            }
        }
    }
    if (rows.empty()) return;

    constexpr size_t kRowsPerPage = 5;
    browser_page_ = std::min(browser_page_, (rows.size() - 1) / kRowsPerPage);
    ArkUiVisibleRect vis{0.0f, 0.0f, 1280.0f, 720.0f};
    if (ui_tree_->get_visible_rect) (void)ui_tree_->get_visible_rect(&vis);
    const float width = std::clamp(vis.width * 0.31f, 220.0f, 420.0f);
    const float row_height = std::clamp(vis.height * 0.052f, 32.0f, 54.0f);
    const float x = vis.origin_x + width * 0.5f + 18.0f;
    const float top = vis.origin_y + vis.height * 0.84f;

    auto label = [&](std::string_view value, float lx, float ly) {
        const std::string s(value);
        const auto h = ui_tree_->create_label(kStoryOverlayOwner, root, s.c_str(), 0.72f, 823);
        if (h == kInvalidNodeHandle) return;
        (void)ui_tree_->set_handle_position(h, lx, ly);
        browser_overlay_nodes_.push_back(h);
    };
    auto button = [&](std::string_view value, float bx, float by, float bw, std::function<void()> click) {
        const auto h = add_overlay_button(root, bx, by, bw, row_height, 822, std::move(click), browser_btn_actions_);
        if (h != kInvalidNodeHandle) browser_overlay_nodes_.push_back(h);
        label(value, bx, by);
    };

    label("Custom stories", x, top);
    const size_t first = browser_page_ * kRowsPerPage;
    for (size_t i = first; i < std::min(first + kRowsPerPage, rows.size()); ++i) {
        auto& row = rows[i];
        const float y = top - row_height * static_cast<float>(i - first + 1);
        if (!is_entry_unlocked(row.entry_id)) {
            label("Locked: " + row.label, x, y);
            continue;
        }
        if (is_entry_completed(row.entry_id)) row.label += " (complete)";
        button(row.label, x, y, width, [this, id = row.entry_id] {
            std::string error;
            if (!start_entry(id, &error)) log(ARK_LOG_WARN, error);
        });
    }
    const float nav_y = top - row_height * static_cast<float>(kRowsPerPage + 1);
    if (browser_page_ > 0) {
        button("Previous", x - width * 0.25f, nav_y, width * 0.44f, [this] {
            if (browser_page_ > 0) --browser_page_;
            render_browser_custom_overlay();
        });
    }
    if (first + kRowsPerPage < rows.size()) {
        button("Next", x + width * 0.25f, nav_y, width * 0.44f, [this] {
            ++browser_page_;
            render_browser_custom_overlay();
        });
    }
}

uint64_t StandaloneStoryExtension::playback_parent() const {
    if (results_root_ != kInvalidNodeHandle) return results_root_;
    std::lock_guard lock(mutex_);
    return browser_root_;
}

void StandaloneStoryExtension::clear_playback_overlay() {
    if (ui_tree_ && ui_tree_->remove_handle_node) {
        for (const auto node : playback_overlay_nodes_) (void)ui_tree_->remove_handle_node(node);
    }
    playback_overlay_nodes_.clear();
    playback_btn_actions_.clear();
}

void StandaloneStoryExtension::clear_playback_media() {
    std::unordered_map<std::string, uint64_t> art;
    {
        std::lock_guard lock(mutex_);
        art.swap(vn_live_art_handles_);
    }
    if (const auto* la = live_art_api(); la && la->destroy_instance) {
        for (const auto& [_, handle] : art) (void)la->destroy_instance(kStoryOverlayOwner, handle);
    }
    if (ui_tree_ && ui_tree_->remove_handle_node && video_node_ != kInvalidNodeHandle) {
        (void)ui_tree_->remove_handle_node(video_node_);
    }
    video_node_ = kInvalidNodeHandle;
    if (services_ && services_->audio_stop_sfx_file && !story_bgm_.empty()) {
        (void)services_->audio_stop_sfx_file(story_bgm_.c_str());
    }
    story_bgm_.clear();
    story_shader_.clear();
}

void StandaloneStoryExtension::render_playback_overlay(const StoryPlaybackState& snap) {
    clear_playback_overlay();
    if (!ui_tree_) return;
    if (!snap.active) {
        clear_playback_media();
        render_browser_custom_overlay();
        return;
    }
    const uint64_t parent = playback_parent();
    if (parent == kInvalidNodeHandle) return;
    clear_browser_custom_overlay();

    ArkUiVisibleRect vis{0.0f, 0.0f, 1280.0f, 720.0f};
    if (ui_tree_->get_visible_rect) (void)ui_tree_->get_visible_rect(&vis);
    const float x = vis.origin_x + vis.width * 0.5f;
    const float y = vis.origin_y + vis.height * 0.17f;
    const float width = vis.width * 0.82f;
    const float row = vis.height * 0.058f;

    auto position = [&](uint64_t node, float px, float py) {
        if (node == kInvalidNodeHandle) return;
        if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(node, px, py);
        playback_overlay_nodes_.push_back(node);
    };
    auto label = [&](std::string_view value, float lx, float ly, float scale) {
        if (!ui_tree_->create_label) return;
        const std::string s(value);
        position(ui_tree_->create_label(kStoryOverlayOwner, parent, s.c_str(), scale, 916), lx, ly);
    };
    auto button = [&](std::string_view value, float bx, float by, float bw, std::function<void()> click) {
        position(add_overlay_button(parent, bx, by, bw, row, 915, std::move(click), playback_btn_actions_), bx, by);
        label(value, bx, by, 0.8f);
    };

    if (!snap.background.empty() && ui_tree_->create_sprite_handle) {
        const auto bg = ui_tree_->create_sprite_handle(kStoryOverlayOwner, parent, snap.background.c_str(), 890);
        if (bg != kInvalidNodeHandle) {
            if (ui_tree_->size_handle_sprite) (void)ui_tree_->size_handle_sprite(bg, vis.width, vis.height);
            if (gfx_ && gfx_->apply_shader_to_handle && !story_shader_.empty()) {
                (void)gfx_->apply_shader_to_handle(bg, story_shader_.c_str());
            }
            position(bg, x, vis.origin_y + vis.height * 0.5f);
        }
    }
    if (!snap.character_sprite.empty() && ui_tree_->create_sprite_handle) {
        position(ui_tree_->create_sprite_handle(kStoryOverlayOwner, parent, snap.character_sprite.c_str(), 895),
                 x, vis.origin_y + vis.height * 0.56f);
    }
    if (ui_tree_->create_draw_node && ui_tree_->draw_solid_rect) {
        const auto panel = ui_tree_->create_draw_node(kStoryOverlayOwner, parent, 910);
        if (panel != kInvalidNodeHandle) {
            (void)ui_tree_->draw_solid_rect(panel, x - width * 0.5f, y - row, width, row * 3.2f, 14, 18, 36, 238);
            playback_overlay_nodes_.push_back(panel);
        }
    }
    if (!snap.speaker.empty()) label(snap.speaker, x, y + row * 1.65f, 0.85f);
    if (!snap.text.empty()) label(snap.text, x, y + row * 0.68f, 0.95f);
    button("Close", x - width * 0.35f, y - row * 0.32f, width * 0.23f, [this] { stop_playback(); });
    if (snap.choices.empty()) {
        button("Continue", x + width * 0.35f, y - row * 0.32f, width * 0.23f, [this] {
            std::string error;
            if (!advance_segment(&error)) log(ARK_LOG_WARN, error);
        });
    } else {
        const float choice_step = std::min(row * 1.25f,
            vis.height * 0.53f / static_cast<float>(snap.choices.size()));
        for (size_t i = 0; i < snap.choices.size(); ++i) {
            const auto& choice = snap.choices[i];
            button(choice.label, x, y + row * 2.4f + choice_step * static_cast<float>(i + 1), width * 0.55f,
                   [this, id = choice.id] {
                       std::string error;
                       if (!choose_branch(id, &error)) log(ARK_LOG_WARN, error);
                   });
        }
    }

    if (services_ && services_->audio_stop_sfx_file && services_->audio_play_sfx_file && snap.bgm != story_bgm_) {
        const auto previous = std::exchange(story_bgm_, {});
        if (!previous.empty()) (void)services_->audio_stop_sfx_file(previous.c_str());
        if (!snap.bgm.empty() && services_->audio_play_sfx_file(snap.bgm.c_str(), true, 1.0f)) {
            story_bgm_ = snap.bgm;
        }
    }
}

bool StandaloneStoryExtension::register_route(StoryRouteSpec spec, std::string* out_error) {
    if (spec.id.empty() || spec.owner_mod_id.empty()) {
        if (out_error) *out_error = "story route requires non-empty id and owner_mod_id";
        return false;
    }
    if (spec.id.starts_with("ark:")) {
        if (out_error) *out_error = "cannot overwrite built-in story route namespace 'ark:'";
        return false;
    }
    {
        std::lock_guard lock(mutex_);
        routes_[spec.id] = spec;
    }
    if (services_ && services_->registry_register_descriptor) {
        const std::string reg_id = spec.id.find(':') != std::string::npos
                                       ? spec.id
                                       : (spec.owner_mod_id + ":" + spec.id);
        ArkRegistryDescriptorSpec desc{};
        desc.description = spec.title.c_str();
        desc.access_tier = 0;
        (void)services_->registry_register_descriptor(
            spec.owner_mod_id.c_str(), "story_route", reg_id.c_str(), &desc, true, nullptr, 0);
    }
    return true;
}

bool StandaloneStoryExtension::register_act(StoryActSpec spec, std::string* out_error) {
    if (spec.id.empty() || spec.route_id.empty() || spec.owner_mod_id.empty()) {
        if (out_error) *out_error = "story act requires non-empty id, route_id, and owner_mod_id";
        return false;
    }
    std::lock_guard lock(mutex_);
    if (routes_.find(spec.route_id) == routes_.end()) {
        if (out_error) *out_error = "unknown story route_id: " + spec.route_id;
        return false;
    }
    acts_[spec.id] = std::move(spec);
    return true;
}

bool StandaloneStoryExtension::register_entry(StoryEntrySpec spec, std::string* out_error) {
    if (spec.id.empty() || spec.act_id.empty() || spec.owner_mod_id.empty()) {
        if (out_error) *out_error = "story entry requires non-empty id, act_id, and owner_mod_id";
        return false;
    }
    if (spec.segments.empty() && !spec.script_text.empty()) {
        spec.segments = parse_vn_script(spec.script_text);
    }
    {
        std::lock_guard lock(mutex_);
        auto act_it = acts_.find(spec.act_id);
        if (act_it == acts_.end()) {
            if (out_error) *out_error = "unknown story act_id: " + spec.act_id;
            return false;
        }
        if (spec.route_id.empty()) spec.route_id = act_it->second.route_id;
        entries_[spec.id] = spec;
    }
    if (services_ && services_->registry_register_descriptor) {
        const std::string reg_id = spec.id.find(':') != std::string::npos
                                       ? spec.id
                                       : (spec.owner_mod_id + ":" + spec.id);
        const std::array<ArkRegistryAttrPair, 2> attrs = {{
            {"act_id", spec.act_id.c_str()},
            {"route_id", spec.route_id.c_str()},
        }};
        ArkRegistryDescriptorSpec desc{};
        desc.description = spec.title.c_str();
        desc.access_tier = 0;
        desc.attributes = attrs.data();
        desc.attribute_count = attrs.size();
        (void)services_->registry_register_descriptor(
            spec.owner_mod_id.c_str(), "story_entry", reg_id.c_str(), &desc, true, nullptr, 0);
    }
    return true;
}

std::vector<StoryRouteSpec> StandaloneStoryExtension::list_routes() const {
    std::lock_guard lock(mutex_);
    std::vector<StoryRouteSpec> out;
    out.reserve(routes_.size());
    for (const auto& [_, r] : routes_) out.push_back(r);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        if (a.order != b.order) return a.order < b.order;
        return a.id < b.id;
    });
    return out;
}

std::vector<StoryActSpec> StandaloneStoryExtension::list_acts(std::string_view route_id) const {
    std::lock_guard lock(mutex_);
    std::vector<StoryActSpec> out;
    for (const auto& [_, a] : acts_) {
        if (!route_id.empty() && a.route_id != route_id) continue;
        out.push_back(a);
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        if (a.order != b.order) return a.order < b.order;
        return a.id < b.id;
    });
    return out;
}

std::vector<StoryEntrySpec> StandaloneStoryExtension::list_entries(std::string_view act_id) const {
    std::lock_guard lock(mutex_);
    std::vector<StoryEntrySpec> out;
    for (const auto& [_, e] : entries_) {
        if (!act_id.empty() && e.act_id != act_id) continue;
        out.push_back(e);
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return out;
}

std::optional<StoryEntrySpec> StandaloneStoryExtension::get_entry(std::string_view entry_id) const {
    std::lock_guard lock(mutex_);
    auto it = entries_.find(std::string(entry_id));
    if (it == entries_.end()) return std::nullopt;
    return it->second;
}

bool StandaloneStoryExtension::is_entry_completed(std::string_view entry_id) const {
    {
        std::lock_guard lock(mutex_);
        if (completed_cache_.count(std::string(entry_id)) > 0) return true;
    }
    if (services_ && services_->storage_get_bool) {
        const std::string key = progress_storage_key(entry_id);
        bool val = false;
        if (services_->storage_get_bool(kStoryProgressBucket, key.c_str(), &val)) return val;
    }
    return false;
}

bool StandaloneStoryExtension::mark_entry_completed(std::string_view entry_id, bool completed, std::string* out_error) {
    {
        std::lock_guard lock(mutex_);
        if (entries_.find(std::string(entry_id)) == entries_.end()) {
            if (out_error) {
                *out_error = "Story entry '" + std::string(entry_id) +
                             "' is not a registered custom story entry (official story mutation prohibited)";
            }
            return false;
        }
        if (completed) completed_cache_.insert(std::string(entry_id));
        else completed_cache_.erase(std::string(entry_id));
    }
    if (services_ && services_->storage_set_bool && services_->storage_save) {
        const std::string key = progress_storage_key(entry_id);
        (void)services_->storage_set_bool(kStoryProgressBucket, key.c_str(), completed);
        (void)services_->storage_save(kStoryProgressBucket);
    }
    return true;
}

bool StandaloneStoryExtension::is_entry_unlocked(std::string_view entry_id, std::string* out_missing_prereq) const {
    std::vector<std::string> prereqs;
    {
        std::lock_guard lock(mutex_);
        auto it = entries_.find(std::string(entry_id));
        if (it == entries_.end()) {
            if (out_missing_prereq) *out_missing_prereq = "unregistered story entry";
            return false;
        }
        prereqs = it->second.prerequisites;
    }
    for (const auto& pre : prereqs) {
        if (!is_entry_completed(pre)) {
            if (out_missing_prereq) *out_missing_prereq = pre;
            return false;
        }
    }
    return true;
}

bool StandaloneStoryExtension::select_route(std::string_view route_id) {
    std::lock_guard lock(mutex_);
    if (routes_.find(std::string(route_id)) == routes_.end()) return false;
    browser_.route_id = std::string(route_id);
    return true;
}

bool StandaloneStoryExtension::select_act(std::string_view act_id) {
    std::lock_guard lock(mutex_);
    auto it = acts_.find(std::string(act_id));
    if (it == acts_.end()) return false;
    browser_.act_id = std::string(act_id);
    browser_.route_id = it->second.route_id;
    return true;
}

bool StandaloneStoryExtension::select_entry(std::string_view entry_id) {
    std::lock_guard lock(mutex_);
    auto it = entries_.find(std::string(entry_id));
    if (it == entries_.end()) return false;
    browser_.entry_id = std::string(entry_id);
    browser_.act_id = it->second.act_id;
    browser_.route_id = it->second.route_id;
    return true;
}

StoryBrowserState StandaloneStoryExtension::browser_state() const {
    std::lock_guard lock(mutex_);
    return browser_;
}

bool StandaloneStoryExtension::apply_segment_locked(const StoryEntrySpec& entry, int32_t seg_index, std::string* out_error) {
    if (seg_index < 0 || static_cast<size_t>(seg_index) >= entry.segments.size()) {
        if (out_error) *out_error = "segment index out of range";
        return false;
    }
    const auto& seg = entry.segments[static_cast<size_t>(seg_index)];
    playback_.active = true;
    playback_.entry_id = entry.id;
    playback_.segment_index = seg_index;
    playback_.segment_count = static_cast<int32_t>(entry.segments.size());
    playback_.speaker = seg.speaker;
    playback_.text = seg.text;
    playback_.background = seg.background;
    playback_.bgm = seg.bgm;
    playback_.character_sprite = seg.character_sprite;
    playback_.choices = seg.choices;
    playback_.waiting_choice = !seg.choices.empty();
    playback_.completed = false;
    return true;
}

bool StandaloneStoryExtension::execute_builtin_command(const StoryEntrySpec& entry,
                                                       const StorySegment& seg,
                                                       StoryPlaybackState& snap,
                                                       std::string* out_error) {
    const auto& args = seg.command_args;
    if (seg.command == "play" && !args.empty()) {
        const int32_t difficulty = args.size() >= 2 ? parse_story_index(args[1]).value_or(2) : 2;
        const int32_t return_index = args.size() >= 4 ? parse_story_index(args[3]).value_or(-1) : 0;
        if (args.size() >= 3 && !set_post_game_return(args[2], return_index)) {
            if (out_error) *out_error = "Invalid story return entry or segment";
            return false;
        }
        if (!launch_story_song(args[0], difficulty, out_error)) return false;
        if (args.size() >= 3) {
            std::lock_guard lock(mutex_);
            playback_.active = false;
            playback_.waiting_choice = false;
            snap = playback_;
        }
    } else if (seg.command == "set" && args.size() >= 2) {
        std::string value = args[1];
        for (size_t i = 2; i < args.size(); ++i) value += " " + args[i];
        if (!set_var(args[0], value)) {
            if (out_error) *out_error = "Failed to save story variable: " + args[0];
            return false;
        }
    } else if (seg.command == "if" && args.size() >= 3 && args[args.size() - 2] == "goto") {
        std::string expression = args.front();
        for (size_t i = 1; i + 2 < args.size(); ++i) expression += " " + args[i];
        if (eval_condition(expression)) {
            const auto target = parse_story_index(args.back());
            if (!target || *target < 0 || static_cast<size_t>(*target) >= entry.segments.size()) {
                if (out_error) *out_error = "Story conditional target is out of range";
                return false;
            }
            std::lock_guard lock(mutex_);
            next_segment_ = *target;
        }
    } else if (seg.command == "live_art" && args.size() >= 2) {
        const auto* la = live_art_api();
        if (!la) return true;
        const auto& operation = args[0];
        const auto& id = args[1];
        uint64_t current = 0;
        {
            std::lock_guard lock(mutex_);
            if (auto it = vn_live_art_handles_.find(id); it != vn_live_art_handles_.end()) {
                current = it->second;
                if (operation == "destroy") vn_live_art_handles_.erase(it);
            }
        }
        if (operation == "show" && ui_tree_ && args.size() >= 3 && la->spawn_layered) {
            const auto parent = playback_parent();
            if (parent == kInvalidNodeHandle) return true;
            ArkUiVisibleRect vis{0.0f, 0.0f, 1280.0f, 720.0f};
            if (ui_tree_->get_visible_rect) (void)ui_tree_->get_visible_rect(&vis);

            ArkLiveArtSimplePart part{};
            part.id = "body";
            part.texture = args[2].c_str();
            part.breath_amp_y = 4.0f;

            std::vector<ArkLiveArtSimpleExpr> exprs;
            for (size_t i = 3; i + 1 < args.size(); i += 2) {
                ArkLiveArtSimpleExpr ex{};
                ex.name = args[i].c_str();
                ex.part_id = "body";
                ex.texture = args[i + 1].c_str();
                exprs.push_back(ex);
            }

            ArkLiveArtSimpleSpawnSpec spec{};
            spec.x = vis.origin_x + vis.width * 0.5f;
            spec.y = vis.origin_y + vis.height * 0.56f;
            spec.scale_x = 1.0f;
            spec.scale_y = 1.0f;
            spec.z_order = 896;
            spec.parts = &part;
            spec.part_count = 1;
            spec.expressions = exprs.empty() ? nullptr : exprs.data();
            spec.expression_count = exprs.size();

            if (const uint64_t art = la->spawn_layered(kStoryOverlayOwner, parent, &spec)) {
                if (current && la->destroy_instance) (void)la->destroy_instance(kStoryOverlayOwner, current);
                std::lock_guard lock(mutex_);
                vn_live_art_handles_[id] = art;
            }
        } else if (current && operation == "expr" && args.size() >= 3 && la->set_expression) {
            (void)la->set_expression(current, args[2].c_str());
        } else if (current && operation == "motion" && args.size() >= 3 && la->trigger_motion) {
            (void)la->trigger_motion(current, args[2].c_str(), 1.0f);
        } else if (current && operation == "destroy" && la->destroy_instance) {
            (void)la->destroy_instance(kStoryOverlayOwner, current);
        }
    } else if (seg.command == "shader" && !args.empty()) {
        if (args[0] == "clear") story_shader_.clear();
        else if (args[0] == "apply" && args.size() >= 2) story_shader_ = args[1];
    } else if (seg.command == "video" && gfx_ && gfx_->play_video_on_node && ui_tree_ && !args.empty()) {
        if (video_node_ != kInvalidNodeHandle && ui_tree_->remove_handle_node) {
            (void)ui_tree_->remove_handle_node(video_node_);
        }
        video_node_ = kInvalidNodeHandle;
        if (args[0] != "stop") {
            const int32_t offset = args.size() >= 2 ? parse_story_index(args[1]).value_or(0) : 0;
            video_node_ = gfx_->play_video_on_node(
                kStoryOverlayOwner, playback_parent(), args[0].c_str(), std::max(0, offset), 900);
        }
    } else if ((seg.command == "voice" || seg.command == "sfx") &&
               services_ && services_->audio_play_sfx_file && !args.empty()) {
        (void)services_->audio_play_sfx_file(args[0].c_str(), false, 1.0f);
    } else if (seg.command == "bgm_play" && !args.empty()) {
        snap.bgm = args[0];
        std::lock_guard lock(mutex_);
        playback_.bgm = snap.bgm;
    }
    return true;
}

void StandaloneStoryExtension::notify_segment_listeners(const StoryPlaybackState& snap) {
    if (!sdk_.bound() || !sdk_.lua() || !sdk_.lua()->lua_invoke_callback) return;
    std::vector<ArkLuaCallbackRef> cbs;
    {
        std::lock_guard lock(mutex_);
        cbs.reserve(seg_subs_.size());
        for (const auto& s : seg_subs_) {
            if (s.cb_ref != ARK_INVALID_LUA_CALLBACK_REF) cbs.push_back(s.cb_ref);
        }
    }
    struct SetupCtx {
        const ArkHostLuaBridgeAPI* lua;
        const StoryPlaybackState* snap;
    };
    SetupCtx sc{sdk_.lua(), &snap};
    auto setup = [](ArkLuaCallContext* call, void* ud) {
        auto* s = static_cast<SetupCtx*>(ud);
        push_story_playback_arg(call, s->lua, *s->snap);
    };
    for (const auto ref : cbs) {
        (void)sdk_.lua()->lua_invoke_callback(sdk_.ctx(), ref, setup, &sc);
    }
}

bool StandaloneStoryExtension::start_entry(std::string_view entry_id, std::string* out_error) {
    return start_entry_at(entry_id, 0, out_error);
}

bool StandaloneStoryExtension::start_entry_at(std::string_view entry_id, int32_t index, std::string* out_error) {
    std::string missing;
    if (!is_entry_unlocked(entry_id, &missing)) {
        if (out_error) *out_error = "Story entry locked; missing prerequisite: " + missing;
        return false;
    }
    const auto entry = get_entry(entry_id);
    if (!entry || !select_entry(entry_id)) return false;
    clear_playback_media();
    if (!entry->segments.empty()) return present_segment(*entry, index, out_error);

    StoryPlaybackState snap;
    snap.entry_id = entry->id;
    snap.completed = true;
    {
        std::lock_guard lock(mutex_);
        snap.native_vn_active = playback_.native_vn_active;
        playback_ = snap;
        next_segment_.reset();
    }
    (void)mark_entry_completed(entry->id, true);
    const bool launched = entry->launch_song_id.empty() ||
        launch_story_song(entry->launch_song_id, entry->launch_difficulty, out_error);
    render_playback_overlay(snap);
    notify_segment_listeners(snap);
    return launched;
}

bool StandaloneStoryExtension::present_segment(const StoryEntrySpec& entry, int32_t index, std::string* out_error) {
    const size_t max_hops = entry.segments.size() + 1;
    for (size_t hop = 0; hop < max_hops; ++hop) {
        StoryPlaybackState snap;
        ArkLuaCallbackRef cmd_ref = ARK_INVALID_LUA_CALLBACK_REF;
        {
            std::lock_guard lock(mutex_);
            if (!apply_segment_locked(entry, index, out_error)) return false;
            const auto& command = entry.segments[static_cast<size_t>(index)].command;
            if (auto it = commands_.find(command); it != commands_.end()) {
                cmd_ref = it->second.cb_ref;
            }
            next_segment_.reset();
            snap = playback_;
        }
        const auto& seg = entry.segments[static_cast<size_t>(index)];
        bool skip_segment = false;
        if (services_ && services_->hooks_dispatch_observers && services_->hooks_run_modifiers) {
            StoryScriptHookContext hctx{entry.id, index, snap.speaker, snap.text, snap.background,
                                        snap.bgm, seg.command, seg.command_args, false};
            (void)services_->hooks_dispatch_observers("ark:story.script", "story_script", &hctx);
            (void)services_->hooks_run_modifiers("ark:story.script", "story_script", &hctx);
            snap.speaker = std::move(hctx.speaker);
            snap.text = std::move(hctx.text);
            snap.background = std::move(hctx.background);
            snap.bgm = std::move(hctx.bgm);
            skip_segment = hctx.skip_segment;
        }
        if (skip_segment) {
            ++index;
            if (static_cast<size_t>(index) >= entry.segments.size()) {
                {
                    std::lock_guard lock(mutex_);
                    playback_.active = false;
                    playback_.waiting_choice = false;
                    playback_.completed = true;
                    snap = playback_;
                }
                (void)mark_entry_completed(entry.id, true);
                const bool launched = entry.launch_song_id.empty() ||
                                      launch_story_song(entry.launch_song_id, entry.launch_difficulty, out_error);
                render_playback_overlay(snap);
                notify_segment_listeners(snap);
                return launched;
            }
            continue;
        }

        const bool has_custom = (cmd_ref != ARK_INVALID_LUA_CALLBACK_REF);
        if (has_custom && sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_invoke_callback_ex) {
            StoryCommandContext cctx{entry.id, index, seg.command, seg.command_args, &snap};
            struct CmdInvokeCtx {
                const ArkHostLuaBridgeAPI* lua;
                StoryCommandContext* cctx;
            };
            CmdInvokeCtx ic{sdk_.lua(), &cctx};
            auto setup = [](ArkLuaCallContext* call, void* ud) {
                auto* c = static_cast<CmdInvokeCtx*>(ud);
                push_story_command_ctx_arg(call, c->lua, *c->cctx);
            };
            auto handle = [](ArkLuaCallContext* call, const ArkValue* results, size_t count, void* ud) {
                auto* c = static_cast<CmdInvokeCtx*>(ud);
                if (count > 0 && results) {
                    apply_story_command_result(call, c->lua, results[0], c->cctx->playback);
                }
            };
            (void)sdk_.lua()->lua_invoke_callback_ex(sdk_.ctx(), cmd_ref, setup, &ic, handle, &ic);
        }

        {
            std::lock_guard lock(mutex_);
            if (!playback_.active || playback_.entry_id != entry.id || playback_.segment_index != index) return true;
            playback_ = snap;
        }
        const bool ok = has_custom || seg.command.empty() ||
                        execute_builtin_command(entry, seg, snap, out_error);
        render_playback_overlay(snap);
        notify_segment_listeners(snap);
        return ok;
    }
    return false;
}

bool StandaloneStoryExtension::advance_segment(std::string* out_error) {
    StoryEntrySpec entry;
    StoryPlaybackState snap;
    int32_t index = 0;
    {
        std::lock_guard lock(mutex_);
        if (!playback_.active || playback_.waiting_choice) {
            if (out_error) {
                *out_error = playback_.waiting_choice ? "Story playback is waiting for a branch choice"
                                                      : "No active story playback";
            }
            return false;
        }
        const auto it = entries_.find(playback_.entry_id);
        if (it == entries_.end()) {
            if (out_error) *out_error = "Active story entry no longer exists";
            return false;
        }
        entry = it->second;
        index = next_segment_.value_or(playback_.segment_index + 1);
        if (index >= playback_.segment_count) {
            playback_.active = false;
            playback_.completed = true;
            snap = playback_;
        }
    }

    if (!snap.completed) return present_segment(entry, index, out_error);

    (void)mark_entry_completed(entry.id, true);
    const bool launched = entry.launch_song_id.empty() ||
        launch_story_song(entry.launch_song_id, entry.launch_difficulty, out_error);
    render_playback_overlay(snap);
    notify_segment_listeners(snap);
    return launched;
}

bool StandaloneStoryExtension::choose_branch(std::string_view choice_id, std::string* out_error) {
    StoryChoiceSpec picked;
    StoryEntrySpec entry;
    bool found = false;
    {
        std::lock_guard lock(mutex_);
        if (!playback_.active || !playback_.waiting_choice) {
            if (out_error) *out_error = "Story playback is not waiting for a choice";
            return false;
        }
        for (const auto& ch : playback_.choices) {
            if (ch.id == choice_id) {
                picked = ch;
                found = true;
                break;
            }
        }
        if (!found) {
            if (out_error) *out_error = "Unknown story choice_id: " + std::string(choice_id);
            return false;
        }
        auto it = entries_.find(playback_.entry_id);
        if (it == entries_.end()) return false;
        entry = it->second;
        if (picked.launch_song_id.empty()) {
            if (picked.next_segment_index >= playback_.segment_count) {
                if (out_error) *out_error = "Story choice target is out of range";
                return false;
            }
            playback_.waiting_choice = false;
            if (picked.next_segment_index >= 0) next_segment_ = picked.next_segment_index;
        }
    }

    if (!picked.launch_song_id.empty()) {
        if (!launch_story_song(picked.launch_song_id, picked.launch_difficulty, out_error)) return false;
        (void)mark_entry_completed(entry.id, true);
        StoryPlaybackState snap;
        {
            std::lock_guard lock(mutex_);
            playback_.active = false;
            playback_.completed = true;
            playback_.waiting_choice = false;
            snap = playback_;
        }
        render_playback_overlay(snap);
        notify_segment_listeners(snap);
        return true;
    }
    return advance_segment(out_error);
}

void StandaloneStoryExtension::stop_playback() {
    clear_playback_overlay();
    clear_playback_media();
    {
        std::lock_guard lock(mutex_);
        playback_.active = false;
        playback_.waiting_choice = false;
        next_segment_.reset();
        game_return_.reset();
    }
    render_browser_custom_overlay();
}

StoryPlaybackState StandaloneStoryExtension::playback_state() const {
    std::lock_guard lock(mutex_);
    return playback_;
}

uint64_t StandaloneStoryExtension::add_segment_lua_listener(std::string mod_id, ArkLuaCallbackRef cb_ref) {
    if (cb_ref == ARK_INVALID_LUA_CALLBACK_REF) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_sub_id_++;
    seg_subs_.push_back(SegSub{id, std::move(mod_id), cb_ref});
    return id;
}

} // namespace ark_story_ext
