#include "chart_service/live_catalog_service.hpp"

#include <algorithm>

namespace ark::runtime {
namespace {

std::string resolve_aff_file_for_rc(const LiveSongSpec& spec, int32_t rc) {
    if (auto it = spec.aff_files.find(rc); it != spec.aff_files.end() && !it->second.empty()) {
        return it->second;
    }
    if (!spec.aff_filename.empty()) return spec.aff_filename;
    if (auto it = spec.aff_files.find(spec.rating_class); it != spec.aff_files.end() && !it->second.empty()) {
        return it->second;
    }
    if (!spec.aff_files.empty()) return spec.aff_files.begin()->second;
    return std::to_string(std::clamp(spec.rating_class, 0, 4)) + ".aff";
}

std::string resolve_jacket_file_for_rc(const LiveSongSpec& spec, int32_t rc, bool small_img) {
    if (small_img) {
        if (auto it = spec.small_jacket_files.find(rc);
            it != spec.small_jacket_files.end() && !it->second.empty()) {
            return it->second;
        }
        if (auto it = spec.jacket_files.find(rc);
            it != spec.jacket_files.end() && !it->second.empty()) {
            return it->second;
        }
        if (!spec.small_jacket_filename.empty()) return spec.small_jacket_filename;
    } else {
        if (auto it = spec.jacket_files.find(rc);
            it != spec.jacket_files.end() && !it->second.empty()) {
            return it->second;
        }
    }
    return spec.jacket_filename.empty() ? std::string("base.jpg") : spec.jacket_filename;
}

std::string resolve_audio_file_for_rc(const LiveSongSpec& spec, int32_t rc, bool preview) {
    if (preview && !spec.preview_audio_filename.empty()) {
        return spec.preview_audio_filename;
    }
    if (auto it = spec.audio_files.find(rc); it != spec.audio_files.end() && !it->second.empty()) {
        return it->second;
    }
    return spec.audio_filename.empty() ? std::string("base.ogg") : spec.audio_filename;
}

std::string join_path(std::string_view dir, std::string_view file) {
    if (dir.empty()) return std::string(file);
    if (file.empty()) return std::string(dir);
    if (dir.back() == '/' || dir.back() == '\\') {
        return std::string(dir) + std::string(file);
    }
    return std::string(dir) + "/" + std::string(file);
}

} // namespace

void LiveCatalogService::mount_song_vfs(const LiveSongSpec& spec) {
    if (!vfs_ || spec.directory.empty()) return;
    const std::string owner = "live_catalog:" + spec.song_id;
    const std::string base_vpath = "songs/" + spec.song_id + "/";

    const std::string default_aff = resolve_aff_file_for_rc(spec, spec.rating_class);
    const std::string jacket_name = spec.jacket_filename.empty() ? "base.jpg" : spec.jacket_filename;
    const std::string small_jacket = spec.small_jacket_filename.empty() ? jacket_name : spec.small_jacket_filename;
    const std::string audio_name = spec.audio_filename.empty() ? "base.ogg" : spec.audio_filename;
    const std::string preview_name = spec.preview_audio_filename.empty() ? audio_name : spec.preview_audio_filename;

    const std::string default_aff_host = join_path(spec.directory, default_aff);
    const std::string audio_host = join_path(spec.directory, audio_name);
    const std::string preview_host = join_path(spec.directory, preview_name);
    const std::string jacket_host = join_path(spec.directory, jacket_name);
    const std::string small_jacket_host = join_path(spec.directory, small_jacket);

    vfs_->mount_directory(owner, 299, base_vpath, spec.directory,
                          core::VfsMountOptions{.dynamic_host_dir = true});
    if (spec.aff_files.empty()) {
        vfs_->mount_file(owner, 300, base_vpath + default_aff, default_aff_host);
        for (int rc = 0; rc <= 4; ++rc) {
            vfs_->mount_file(owner, 300, base_vpath + std::to_string(rc) + ".aff", default_aff_host);
        }
    } else {
        for (const auto& [rc, fname] : spec.aff_files) {
            if (rc < 0 || rc > 4 || fname.empty()) continue;
            vfs_->mount_file(owner, 300, base_vpath + std::to_string(rc) + ".aff",
                             join_path(spec.directory, fname));
        }
    }
    for (int rc = 0; rc <= 4; ++rc) {
        const std::string rc_audio = join_path(spec.directory, resolve_audio_file_for_rc(spec, rc, false));
        vfs_->mount_file(owner, 300, base_vpath + std::to_string(rc) + ".ogg", rc_audio);
    }
    vfs_->mount_file(owner, 300, base_vpath + "base.ogg", audio_host);
    vfs_->mount_file(owner, 300, base_vpath + "preview.ogg", preview_host);

    for (const char* name : {"base.jpg", "base.png", "1080_base.jpg", "1080_base.png"}) {
        vfs_->mount_file(owner, 300, base_vpath + name, jacket_host);
    }
    for (const char* name : {"base_256.jpg", "base_256.png", "1080_base_256.jpg", "1080_base_256.png",
                             "base_128.jpg", "base_128.png"}) {
        vfs_->mount_file(owner, 300, base_vpath + name, small_jacket_host);
    }
    for (const auto& [rc, fname] : spec.jacket_files) {
        if (rc < 0 || rc > 4 || fname.empty()) continue;
        const std::string host_j = join_path(spec.directory, fname);
        const std::string rcs = std::to_string(rc);
        vfs_->mount_file(owner, 300, base_vpath + rcs + ".jpg", host_j);
        vfs_->mount_file(owner, 300, base_vpath + rcs + ".png", host_j);
        vfs_->mount_file(owner, 300, base_vpath + "1080_" + rcs + ".jpg", host_j);
        vfs_->mount_file(owner, 300, base_vpath + "1080_" + rcs + ".png", host_j);
    }
    for (const auto& [rc, fname] : spec.small_jacket_files) {
        if (rc < 0 || rc > 4 || fname.empty()) continue;
        const std::string host_sj = join_path(spec.directory, fname);
        const std::string rcs = std::to_string(rc);
        vfs_->mount_file(owner, 300, base_vpath + rcs + "_256.jpg", host_sj);
        vfs_->mount_file(owner, 300, base_vpath + rcs + "_256.png", host_sj);
        vfs_->mount_file(owner, 300, base_vpath + "1080_" + rcs + "_256.jpg", host_sj);
        vfs_->mount_file(owner, 300, base_vpath + "1080_" + rcs + "_256.png", host_sj);
    }

    if (!spec.background_filename.empty()) {
        const std::string key = "custombg_" + spec.song_id + "_" + spec.revision;
        const std::string host_bg = join_path(spec.directory, spec.background_filename);
        vfs_->mount_file(owner, 300, "img/bg/" + key + ".jpg", host_bg);
        vfs_->mount_file(owner, 300, "img/bg/" + key + ".png", host_bg);
        vfs_->mount_file(owner, 300, "img/bg/1080/" + key + ".jpg", host_bg);
        vfs_->mount_file(owner, 300, "img/bg/1080/" + key + ".png", host_bg);
        vfs_->mount_file(owner, 300, base_vpath + spec.background_filename, host_bg);
    }
    for (const auto& [rc, fname] : spec.background_files) {
        if (rc < 0 || rc > 4 || fname.empty()) continue;
        const std::string key = "custombg_" + spec.song_id + "_" + spec.revision + "_d" + std::to_string(rc);
        const std::string host_bg = join_path(spec.directory, fname);
        vfs_->mount_file(owner, 300, "img/bg/" + key + ".jpg", host_bg);
        vfs_->mount_file(owner, 300, "img/bg/" + key + ".png", host_bg);
        vfs_->mount_file(owner, 300, "img/bg/1080/" + key + ".jpg", host_bg);
        vfs_->mount_file(owner, 300, "img/bg/1080/" + key + ".png", host_bg);
        vfs_->mount_file(owner, 300, base_vpath + fname, host_bg);
    }
}

void LiveCatalogService::unmount_song_vfs(std::string_view song_id) {
    if (!vfs_) return;
    vfs_->unmount_mod("live_catalog:" + std::string(song_id));
}

void LiveCatalogService::mount_pack_cover_vfs(std::string_view pack_id, std::string_view cover_path) {
    if (!vfs_ || pack_id.empty()) return;
    const std::string owner = "live_catalog_pack:" + std::string(pack_id);
    vfs_->unmount_mod(owner);
    if (cover_path.empty()) return;
    const std::string pid(pack_id);
    const std::string host(cover_path);
    vfs_->mount_file(owner, 300, "img/pack/select_" + pid + ".png", host);
    vfs_->mount_file(owner, 300, "img/pack/1080_select_" + pid + ".png", host);
    vfs_->mount_file(owner, 300, "img/pack/" + pid + ".png", host);
    vfs_->mount_file(owner, 300, "img/pack/1080_" + pid + ".png", host);
    vfs_->mount_file(owner, 300, "songs/pack/select_" + pid + ".png", host);
    vfs_->mount_file(owner, 300, "songs/pack/1080_select_" + pid + ".png", host);
    vfs_->mount_file(owner, 300, "songs/pack/1080/select_" + pid + ".png", host);
}

void LiveCatalogService::unmount_pack_cover_vfs(std::string_view pack_id) {
    if (!vfs_ || pack_id.empty()) return;
    vfs_->unmount_mod("live_catalog_pack:" + std::string(pack_id));
}

std::optional<std::string> LiveCatalogService::resolve_custom_aff_path(
    std::string_view song_id, int32_t rating_class) const {
    std::lock_guard lock(data_mutex_);
    auto it = active_songs_.find(std::string(song_id));
    if (it == active_songs_.end() || !it->second) return std::nullopt;
    const auto& s = it->second->spec;
    return join_path(s.directory, resolve_aff_file_for_rc(s, rating_class));
}

std::optional<std::string> LiveCatalogService::resolve_custom_jacket_path(
    std::string_view song_id, int32_t rating_class, bool small_img) const {
    std::lock_guard lock(data_mutex_);
    auto it = active_songs_.find(std::string(song_id));
    if (it == active_songs_.end() || !it->second) return std::nullopt;
    const auto& s = it->second->spec;
    return join_path(s.directory, resolve_jacket_file_for_rc(s, rating_class, small_img));
}

std::optional<std::string> LiveCatalogService::resolve_custom_audio_path(
    std::string_view song_id, int32_t rating_class, bool preview) const {
    std::lock_guard lock(data_mutex_);
    auto it = active_songs_.find(std::string(song_id));
    if (it == active_songs_.end() || !it->second) return std::nullopt;
    const auto& s = it->second->spec;
    return join_path(s.directory, resolve_audio_file_for_rc(s, rating_class, preview));
}

bool LiveCatalogService::handle_pack_image_path(void* pack, std::string* out_path) const {
    if (!pack || !out_path || !has_custom_packs_.load(std::memory_order_acquire)) return false;
    const auto id = bindings::PackView(pack, bindings_.get()).id_view();
    if (!id) return false;
    std::lock_guard lock(data_mutex_);
    if (!created_custom_pack_ptrs_.contains(pack)) return false;
    const auto entry = registered_packs_.find(std::string(*id));
    if (entry == registered_packs_.end() || entry->second.cover_path.empty()) return false;
    *out_path = entry->second.cover_path;
    return true;
}

bool LiveCatalogService::handle_aff_path(void* song, uint32_t rating_class, std::string* out_path) const {
    if (!song || !out_path || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    auto it = retained_songs_by_ptr_.find(song);
    if (it == retained_songs_by_ptr_.end() || !it->second) return false;
    const auto& s = it->second->spec;
    *out_path = join_path(s.directory, resolve_aff_file_for_rc(s, static_cast<int32_t>(rating_class)));
    return !out_path->empty();
}

bool LiveCatalogService::handle_jacket_path(void* song, uint32_t rating_class,
                                            bool small_img, std::string* out_path) const {
    if (!song || !out_path || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    auto it = retained_songs_by_ptr_.find(song);
    if (it == retained_songs_by_ptr_.end() || !it->second) return false;
    const auto& s = it->second->spec;
    *out_path = join_path(s.directory, resolve_jacket_file_for_rc(s, static_cast<int32_t>(rating_class), small_img));
    return !out_path->empty();
}

bool LiveCatalogService::handle_audio_path(void* song, uint32_t rating_class,
                                           bool preview, std::string* out_path) const {
    if (!song || !out_path || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    auto it = retained_songs_by_ptr_.find(song);
    if (it == retained_songs_by_ptr_.end() || !it->second) return false;
    const auto& s = it->second->spec;
    *out_path = join_path(s.directory, resolve_audio_file_for_rc(s, static_cast<int32_t>(rating_class), preview));
    return !out_path->empty();
}

} // namespace ark::runtime
