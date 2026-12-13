/**
 * Standalone Replay Extension — Binary `.arkrep` Codec & Disk/PB Persistence.
 */

#include "replay_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

namespace ark_replay_ext {
namespace {

namespace fs = std::filesystem;

constexpr char kReplayMagic[8] = {'A', 'R', 'K', 'R', 'E', 'P', '0', '1'};
constexpr uint32_t kMaxSongIdBytes = 256;
constexpr uint32_t kMaxModifierIdBytes = 128;

uint32_t crc32_compute(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = (crc & 1u) ? 0xEDB88320u : 0u;
            crc = (crc >> 1) ^ mask;
        }
    }
    return ~crc;
}

bool is_safe_replay_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 96) return false;
    if (id.front() == '.' || id.find("..") != std::string_view::npos) return false;
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool replace_replay_file(const fs::path& dst, std::string_view bytes) {
    auto tmp = dst;
    tmp += ".tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    if (!bytes.empty()) out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();

    std::error_code ec;
    if (out) {
        fs::rename(tmp, dst, ec);
        if (!ec) return true;
    }
    fs::remove(tmp, ec);
    return false;
}

void write_u8(std::vector<uint8_t>& buf, uint8_t v) { buf.push_back(v); }
void write_u32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}
void write_i32(std::vector<uint8_t>& buf, int32_t v) { write_u32(buf, static_cast<uint32_t>(v)); }
void write_u64(std::vector<uint8_t>& buf, uint64_t v) {
    for (int i = 0; i < 8; ++i) buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
}
void write_i64(std::vector<uint8_t>& buf, int64_t v) { write_u64(buf, static_cast<uint64_t>(v)); }
void write_f32(std::vector<uint8_t>& buf, float v) {
    const float safe = std::isfinite(v) ? v : 0.0f;
    uint32_t bits = 0;
    std::memcpy(&bits, &safe, sizeof(bits));
    write_u32(buf, bits);
}
void write_str(std::vector<uint8_t>& buf, std::string_view s) {
    write_u32(buf, static_cast<uint32_t>(s.size()));
    buf.insert(buf.end(), s.begin(), s.end());
}

struct BinReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;

    bool read_u8(uint8_t& out) noexcept {
        if (pos + 1 > size) return false;
        out = data[pos++];
        return true;
    }
    bool read_u32(uint32_t& out) noexcept {
        if (pos + 4 > size) return false;
        out = static_cast<uint32_t>(data[pos]) |
              (static_cast<uint32_t>(data[pos + 1]) << 8) |
              (static_cast<uint32_t>(data[pos + 2]) << 16) |
              (static_cast<uint32_t>(data[pos + 3]) << 24);
        pos += 4;
        return true;
    }
    bool read_i32(int32_t& out) noexcept {
        uint32_t u = 0;
        if (!read_u32(u)) return false;
        out = static_cast<int32_t>(u);
        return true;
    }
    bool read_u64(uint64_t& out) noexcept {
        if (pos + 8 > size) return false;
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= (static_cast<uint64_t>(data[pos + i]) << (i * 8));
        pos += 8;
        out = v;
        return true;
    }
    bool read_i64(int64_t& out) noexcept {
        uint64_t u = 0;
        if (!read_u64(u)) return false;
        out = static_cast<int64_t>(u);
        return true;
    }
    bool read_f32(float& out) noexcept {
        uint32_t bits = 0;
        if (!read_u32(bits)) return false;
        float v = 0.0f;
        std::memcpy(&v, &bits, sizeof(v));
        out = std::isfinite(v) ? v : 0.0f;
        return true;
    }
    bool read_str(std::string& out, uint32_t max_len = 65535) {
        uint32_t len = 0;
        if (!read_u32(len) || len > max_len || pos + len > size) return false;
        out.assign(reinterpret_cast<const char*>(data + pos), len);
        pos += len;
        return true;
    }
};

std::vector<uint8_t> serialize_binary(const ReplayData& data) {
    if (!is_safe_replay_id(data.summary.replay_id) ||
        !validate_recording_ids(data.summary.song_id, data.summary.active_modifiers)) {
        return {};
    }
    std::vector<uint8_t> payload;
    payload.reserve(256 + data.touches.size() * 21 + data.judgements.size() * 45 + data.checkpoints.size() * 36);
    write_u32(payload, kFormatVersion);
    write_str(payload, data.summary.replay_id);
    write_str(payload, data.summary.song_id);
    write_i32(payload, data.summary.difficulty);
    write_i64(payload, data.summary.recorded_at_unix);
    write_i32(payload, data.summary.duration_ms);
    write_u64(payload, data.summary.chart_revision);

    const uint32_t mod_cnt = static_cast<uint32_t>(std::min<size_t>(data.summary.active_modifiers.size(), 64));
    write_u32(payload, mod_cnt);
    for (uint32_t i = 0; i < mod_cnt; ++i) write_str(payload, data.summary.active_modifiers[i]);

    write_i32(payload, data.summary.total_score);
    write_i32(payload, data.summary.ex_score);
    write_i32(payload, data.summary.max_combo);
    write_i32(payload, data.summary.max_pure);
    write_i32(payload, data.summary.pure);
    write_i32(payload, data.summary.far);
    write_i32(payload, data.summary.lost);
    write_f32(payload, data.summary.final_hp);
    write_u8(payload, data.summary.cleared ? 1 : 0);
    write_f32(payload, data.summary.mean_delta_ms);
    write_f32(payload, data.summary.unstable_rate);

    const uint32_t t_cnt = static_cast<uint32_t>(std::min(data.touches.size(), kMaxTouchSamples));
    write_u32(payload, t_cnt);
    for (uint32_t i = 0; i < t_cnt; ++i) {
        const auto& t = data.touches[i];
        write_i32(payload, t.time_ms);
        write_u8(payload, t.phase);
        write_i64(payload, t.touch_id);
        write_f32(payload, t.x);
        write_f32(payload, t.y);
    }

    const uint32_t j_cnt = static_cast<uint32_t>(std::min(data.judgements.size(), kMaxJudgeSamples));
    write_u32(payload, j_cnt);
    for (uint32_t i = 0; i < j_cnt; ++i) {
        const auto& j = data.judgements[i];
        write_i32(payload, j.time_ms);
        write_i32(payload, j.note_time_ms);
        write_i32(payload, j.delta_ms);
        write_i32(payload, j.judge_type);
        write_i32(payload, j.early_late);
        write_u8(payload, j.note_kind);
        write_i32(payload, j.lane);
        write_i32(payload, j.score);
        write_i32(payload, j.combo);
        write_f32(payload, j.hp);
        write_f32(payload, j.x);
        write_f32(payload, j.y);
    }

    const uint32_t cp_cnt = static_cast<uint32_t>(std::min(data.checkpoints.size(), kMaxJudgeSamples));
    write_u32(payload, cp_cnt);
    for (uint32_t i = 0; i < cp_cnt; ++i) {
        const auto& cp = data.checkpoints[i];
        write_i32(payload, cp.time_ms);
        write_i32(payload, cp.score);
        write_i32(payload, cp.ex_score);
        write_i32(payload, cp.combo);
        write_f32(payload, cp.hp);
        write_i32(payload, cp.max_pure);
        write_i32(payload, cp.pure);
        write_i32(payload, cp.far);
        write_i32(payload, cp.lost);
    }

    // Format v2 trailer: partner character, skill seal/active state, and gauge mode.
    write_i32(payload, data.summary.partner_id);
    write_u8(payload, static_cast<uint8_t>(data.summary.skill_sealed));
    write_u8(payload, static_cast<uint8_t>(data.summary.skill_active));
    write_i32(payload, data.summary.scene_gauge_type);
    write_i32(payload, data.summary.effective_gauge_type);
    write_i32(payload, data.summary.gauge_visual);

    if (data.summary.format_version >= 3) {
        write_u8(payload, data.summary.not_saved ? 1u : 0u);
        write_u32(payload, static_cast<uint32_t>(data.summary.modifier_config.size()));
        for (const auto& item : data.summary.modifier_config) {
            write_str(payload, item.modifier_id);
            write_str(payload, item.key);
            write_str(payload, item.value);
        }
    }

    const uint32_t crc = crc32_compute(payload.data(), payload.size());
    std::vector<uint8_t> out;
    out.reserve(12 + payload.size());
    out.insert(out.end(), std::begin(kReplayMagic), std::end(kReplayMagic));
    write_u32(out, crc);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

std::optional<ReplayData> deserialize_binary(const uint8_t* bytes, size_t size, std::string* out_error = nullptr) {
    if (!bytes || size < 16) {
        fail(out_error, "replay data too short");
        return std::nullopt;
    }
    if (std::memcmp(bytes, kReplayMagic, sizeof(kReplayMagic)) != 0) {
        fail(out_error, "invalid replay magic header");
        return std::nullopt;
    }
    BinReader hdr{bytes + 8, size - 8, 0};
    uint32_t expected_crc = 0;
    if (!hdr.read_u32(expected_crc)) {
        fail(out_error, "truncated replay header");
        return std::nullopt;
    }
    if (crc32_compute(bytes + 12, size - 12) != expected_crc) {
        fail(out_error, "replay CRC32 integrity mismatch");
        return std::nullopt;
    }

    BinReader r{bytes + 12, size - 12, 0};
    ReplayData out;
    if (!r.read_u32(out.summary.format_version) ||
        out.summary.format_version < kMinSupportedFormatVersion ||
        out.summary.format_version > kFormatVersion) {
        fail(out_error, "unsupported replay format version");
        return std::nullopt;
    }
    if (!r.read_str(out.summary.replay_id, 128) ||
        !r.read_str(out.summary.song_id, kMaxSongIdBytes) ||
        !r.read_i32(out.summary.difficulty) ||
        !r.read_i64(out.summary.recorded_at_unix) ||
        !r.read_i32(out.summary.duration_ms) ||
        !r.read_u64(out.summary.chart_revision)) {
        fail(out_error, "corrupt replay metadata");
        return std::nullopt;
    }
    if (!is_safe_replay_id(out.summary.replay_id)) {
        fail(out_error, "unsafe replay_id in binary payload");
        return std::nullopt;
    }

    uint32_t mod_cnt = 0;
    if (!r.read_u32(mod_cnt) || mod_cnt > 64) {
        fail(out_error, "invalid modifier count in replay");
        return std::nullopt;
    }
    out.summary.active_modifiers.reserve(mod_cnt);
    for (uint32_t i = 0; i < mod_cnt; ++i) {
        std::string m;
        if (!r.read_str(m, kMaxModifierIdBytes)) {
            fail(out_error, "truncated modifier id in replay");
            return std::nullopt;
        }
        out.summary.active_modifiers.push_back(std::move(m));
    }

    uint8_t cleared_u8 = 0;
    if (!r.read_i32(out.summary.total_score) ||
        !r.read_i32(out.summary.ex_score) ||
        !r.read_i32(out.summary.max_combo) ||
        !r.read_i32(out.summary.max_pure) ||
        !r.read_i32(out.summary.pure) ||
        !r.read_i32(out.summary.far) ||
        !r.read_i32(out.summary.lost) ||
        !r.read_f32(out.summary.final_hp) ||
        !r.read_u8(cleared_u8) ||
        !r.read_f32(out.summary.mean_delta_ms) ||
        !r.read_f32(out.summary.unstable_rate)) {
        fail(out_error, "truncated replay summary");
        return std::nullopt;
    }
    out.summary.cleared = (cleared_u8 != 0);

    uint32_t t_cnt = 0;
    if (!r.read_u32(t_cnt) || t_cnt > kMaxTouchSamples) {
        fail(out_error, "invalid touch sample count");
        return std::nullopt;
    }
    out.touches.reserve(t_cnt);
    for (uint32_t i = 0; i < t_cnt; ++i) {
        ReplayTouchSample t;
        if (!r.read_i32(t.time_ms) || !r.read_u8(t.phase) || !r.read_i64(t.touch_id) ||
            !r.read_f32(t.x) || !r.read_f32(t.y)) {
            fail(out_error, "truncated touch stream");
            return std::nullopt;
        }
        out.touches.push_back(t);
    }

    uint32_t j_cnt = 0;
    if (!r.read_u32(j_cnt) || j_cnt > kMaxJudgeSamples) {
        fail(out_error, "invalid judgement sample count");
        return std::nullopt;
    }
    out.judgements.reserve(j_cnt);
    for (uint32_t i = 0; i < j_cnt; ++i) {
        ReplayJudgeSample j;
        if (!r.read_i32(j.time_ms) || !r.read_i32(j.note_time_ms) || !r.read_i32(j.delta_ms) ||
            !r.read_i32(j.judge_type) || !r.read_i32(j.early_late) || !r.read_u8(j.note_kind) ||
            !r.read_i32(j.lane) || !r.read_i32(j.score) || !r.read_i32(j.combo) ||
            !r.read_f32(j.hp) || !r.read_f32(j.x) || !r.read_f32(j.y)) {
            fail(out_error, "truncated judgement stream");
            return std::nullopt;
        }
        out.judgements.push_back(j);
    }

    uint32_t cp_cnt = 0;
    if (!r.read_u32(cp_cnt) || cp_cnt > kMaxJudgeSamples) {
        fail(out_error, "invalid checkpoint count");
        return std::nullopt;
    }
    out.checkpoints.reserve(cp_cnt);
    for (uint32_t i = 0; i < cp_cnt; ++i) {
        ReplayCheckpoint cp;
        if (!r.read_i32(cp.time_ms) || !r.read_i32(cp.score) || !r.read_i32(cp.ex_score) ||
            !r.read_i32(cp.combo) || !r.read_f32(cp.hp) || !r.read_i32(cp.max_pure) ||
            !r.read_i32(cp.pure) || !r.read_i32(cp.far) || !r.read_i32(cp.lost)) {
            fail(out_error, "truncated checkpoint stream");
            return std::nullopt;
        }
        out.checkpoints.push_back(cp);
    }

    if (out.summary.format_version >= 2) {
        uint8_t sealed_u8 = static_cast<uint8_t>(-1);
        uint8_t active_u8 = static_cast<uint8_t>(-1);
        if (!r.read_i32(out.summary.partner_id) ||
            !r.read_u8(sealed_u8) ||
            !r.read_u8(active_u8) ||
            !r.read_i32(out.summary.scene_gauge_type) ||
            !r.read_i32(out.summary.effective_gauge_type) ||
            !r.read_i32(out.summary.gauge_visual)) {
            fail(out_error, "truncated v2 replay gauge metadata");
            return std::nullopt;
        }
        out.summary.skill_sealed = static_cast<int8_t>(sealed_u8);
        out.summary.skill_active = static_cast<int8_t>(active_u8);
    }
    if (out.summary.format_version >= 3) {
        uint8_t not_saved = 0;
        uint32_t config_count = 0;
        if (!r.read_u8(not_saved) || not_saved > 1 || !r.read_u32(config_count) || config_count > 256) {
            fail(out_error, "invalid replay modifier metadata");
            return std::nullopt;
        }
        out.summary.not_saved = not_saved != 0;
        for (uint32_t i = 0; i < config_count; ++i) {
            ReplayModifierConfig item;
            if (!r.read_str(item.modifier_id, kMaxModifierIdBytes) || !r.read_str(item.key, 64) ||
                !r.read_str(item.value, 256)) {
                fail(out_error, "truncated replay modifier metadata");
                return std::nullopt;
            }
            out.summary.modifier_config.push_back(std::move(item));
        }
    }

    std::stable_sort(out.touches.begin(), out.touches.end(), [](const auto& a, const auto& b) {
        return a.time_ms < b.time_ms;
    });
    std::stable_sort(out.judgements.begin(), out.judgements.end(), [](const auto& a, const auto& b) {
        return a.time_ms < b.time_ms;
    });
    std::stable_sort(out.checkpoints.begin(), out.checkpoints.end(), [](const auto& a, const auto& b) {
        return a.time_ms < b.time_ms;
    });

    out.summary.touch_count = out.touches.size();
    out.summary.judge_count = out.judgements.size();
    return out;
}

} // namespace

bool fail(std::string* out_error, std::string_view msg) {
    if (out_error) *out_error = std::string(msg);
    return false;
}

int32_t compute_ex_score(int32_t max_pure, int32_t pure) noexcept {
    return std::max<int32_t>(0, max_pure) * 2 + std::max<int32_t>(0, pure);
}

bool has_recorded_gauge_context(const ReplaySummary& s) noexcept {
    return s.partner_id >= 0 || s.skill_sealed >= 0 || s.skill_active >= 0 ||
           s.scene_gauge_type >= 0 || s.effective_gauge_type >= 0;
}

void copy_cstr(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

std::string pb_key(std::string_view song_id, int32_t difficulty) {
    return std::string(song_id) + "#" + std::to_string(difficulty);
}

bool validate_recording_ids(std::string_view song_id, const std::vector<std::string>& modifiers,
                            std::string* out_error) {
    if (song_id.empty()) return fail(out_error, "song_id required for replay recording");
    if (song_id.size() > kMaxSongIdBytes) {
        return fail(out_error, "song_id exceeds the 256-byte replay limit");
    }
    if (std::any_of(modifiers.begin(), modifiers.end(), [](const std::string& id) {
            return id.size() > kMaxModifierIdBytes;
        })) {
        return fail(out_error, "modifier_id exceeds the 128-byte replay limit");
    }
    return true;
}

ReplayCheckpoint sample_checkpoint_at(const std::vector<ReplayCheckpoint>& cps, int32_t time_ms) noexcept {
    ReplayCheckpoint zero{};
    if (cps.empty()) return zero;
    auto it = std::upper_bound(
        cps.begin(), cps.end(), time_ms,
        [](int32_t t, const ReplayCheckpoint& cp) { return t < cp.time_ms; });
    if (it == cps.begin()) return zero;
    return *(it - 1);
}

std::vector<ReplaySummary> StandaloneReplayExtension::list_replays(std::string_view song_id_filter,
                                                                   int32_t difficulty_filter) const {
    std::unordered_map<std::string, ReplaySummary> merged;
    std::string dir;
    {
        std::lock_guard lock(mutex_);
        dir = replays_dir_;
        for (const auto& [id, data] : memory_replays_) {
            merged[id] = data.summary;
        }
    }

    if (!dir.empty()) {
        std::error_code ec;
        if (fs::exists(dir, ec) && fs::is_directory(dir, ec)) {
            for (const auto& entry : fs::directory_iterator(dir, ec)) {
                if (!entry.is_regular_file(ec)) continue;
                if (entry.path().extension() != ".arkrep") continue;
                const std::string stem = entry.path().stem().string();
                if (!is_safe_replay_id(stem) || merged.contains(stem)) continue;
                if (auto loaded = load_replay(stem)) {
                    merged[stem] = loaded->summary;
                }
            }
        }
    }

    std::vector<ReplaySummary> out;
    for (const auto& [_, s] : merged) {
        if (!song_id_filter.empty() && s.song_id != song_id_filter) continue;
        if (difficulty_filter >= 0 && s.difficulty != difficulty_filter) continue;
        out.push_back(s);
    }
    std::sort(out.begin(), out.end(), [](const ReplaySummary& a, const ReplaySummary& b) {
        if (a.recorded_at_unix != b.recorded_at_unix) return a.recorded_at_unix > b.recorded_at_unix;
        return a.replay_id < b.replay_id;
    });
    return out;
}

std::optional<ReplayData> StandaloneReplayExtension::load_replay(std::string_view replay_id,
                                                                 std::string* out_error) const {
    if (!is_safe_replay_id(replay_id)) {
        fail(out_error, "unsafe replay_id");
        return std::nullopt;
    }
    std::string dir;
    {
        std::lock_guard lock(mutex_);
        if (const auto it = memory_replays_.find(std::string(replay_id)); it != memory_replays_.end()) {
            return it->second;
        }
        dir = replays_dir_;
    }
    if (dir.empty()) {
        fail(out_error, "replay not found");
        return std::nullopt;
    }
    const fs::path p = fs::path(dir) / (std::string(replay_id) + ".arkrep");
    std::ifstream in(p, std::ios::binary);
    if (!in.is_open()) {
        fail(out_error, "replay file not found");
        return std::nullopt;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
    return deserialize_binary(bytes.data(), bytes.size(), out_error);
}

bool StandaloneReplayExtension::delete_replay(std::string_view replay_id) {
    if (!is_safe_replay_id(replay_id)) return false;
    std::lock_guard lock(mutex_);
    auto updated_index = pb_index_;
    const auto removed_entries = std::erase_if(updated_index, [&](const auto& entry) {
        return entry.second.replay_id == replay_id;
    });
    if (removed_entries > 0) {
        if (!save_pb_index_locked(updated_index)) return false;
        pb_index_ = std::move(updated_index);
    }

    bool removed_file = false;
    const std::string id(replay_id);
    if (!replays_dir_.empty()) {
        std::error_code ec;
        removed_file = fs::remove(fs::path(replays_dir_) / (id + ".arkrep"), ec);
        if (ec) return false;
    }
    std::erase(pending_saves_, id);
    return memory_replays_.erase(id) > 0 || removed_file;
}

bool StandaloneReplayExtension::get_pb_replay_id(std::string_view song_id, int32_t difficulty,
                                                 char* out, size_t cap) const {
    if (song_id.empty() || !out || cap == 0) return false;
    std::lock_guard lock(mutex_);
    const auto it = pb_index_.find(pb_key(song_id, difficulty));
    if (it == pb_index_.end()) return false;
    copy_cstr(out, cap, it->second.replay_id);
    return true;
}

std::optional<std::string> StandaloneReplayExtension::get_pb_replay_id_str(std::string_view song_id,
                                                                           int32_t difficulty) const {
    if (song_id.empty()) return std::nullopt;
    std::lock_guard lock(mutex_);
    const auto it = pb_index_.find(pb_key(song_id, difficulty));
    if (it == pb_index_.end()) return std::nullopt;
    return it->second.replay_id;
}

bool StandaloneReplayExtension::save_replay_locked(const ReplayData& data) {
    std::error_code ec;
    if (replays_dir_.empty()) return false;
    fs::create_directories(replays_dir_, ec);
    if (ec) return false;
    const auto bytes = serialize_binary(data);
    if (bytes.empty()) return false;
    const auto dst = fs::path(replays_dir_) / (data.summary.replay_id + ".arkrep");
    const std::string_view encoded(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!replace_replay_file(dst, encoded)) {
        return false;
    }
    return update_pb_if_better_locked(data.summary);
}

void StandaloneReplayExtension::load_pb_index_locked() {
    if (replays_dir_.empty()) return;
    const fs::path p = fs::path(replays_dir_) / "pb_index.dat";
    std::ifstream in(p, std::ios::in);
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        const size_t p1 = line.find('|');
        if (p1 == std::string::npos) continue;
        const size_t p2 = line.find('|', p1 + 1);
        if (p2 == std::string::npos) continue;
        const std::string key = line.substr(0, p1);
        const int32_t score = static_cast<int32_t>(std::strtol(line.substr(p1 + 1, p2 - p1 - 1).c_str(), nullptr, 10));
        const std::string rid = line.substr(p2 + 1);
        std::error_code ec;
        if (!key.empty() && is_safe_replay_id(rid) &&
            fs::is_regular_file(p.parent_path() / (rid + ".arkrep"), ec)) {
            pb_index_[key] = PbEntry{score, rid};
        }
    }
}

bool StandaloneReplayExtension::save_pb_index_locked(const std::unordered_map<std::string, PbEntry>& index) const {
    if (replays_dir_.empty()) return false;
    std::ostringstream out;
    for (const auto& [key, entry] : index) {
        out << key << "|" << entry.best_score << "|" << entry.replay_id << "\n";
    }
    return out && replace_replay_file(fs::path(replays_dir_) / "pb_index.dat", out.str());
}

bool StandaloneReplayExtension::update_pb_if_better_locked(const ReplaySummary& summary) {
    if (summary.not_saved) return true;
    const std::string key = pb_key(summary.song_id, summary.difficulty);
    const auto it = pb_index_.find(key);
    if (it != pb_index_.end() && summary.total_score < it->second.best_score) return true;
    auto updated_index = pb_index_;
    updated_index[key] = PbEntry{summary.total_score, summary.replay_id};
    if (!save_pb_index_locked(updated_index)) return false;
    pb_index_ = std::move(updated_index);
    return true;
}

} // namespace ark_replay_ext
