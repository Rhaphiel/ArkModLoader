#include "platform_bridge/platform_bridge_service.hpp"
#include "host/generated/ark_platform_bridge_api.generated.hpp"
#include "ark/core/crc32.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/json.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "data/package_repackager.hpp"
#include "data/zip_archive.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <thread>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace ark::runtime {

namespace {

namespace fs = std::filesystem;

// OS callbacks can outlive a host. Never reuse request numbers on a fresh bridge.
uint64_t next_platform_bridge_seq() noexcept {
    static std::atomic<uint64_t> seq{1};
    return seq.fetch_add(1, std::memory_order_relaxed);
}

void copy_cstr(const std::string& src, char* dst, size_t cap) {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

/* ==================== Pure-C++ RFC 6234 SHA-256 ==================== */
class Sha256Ctx {
public:
    Sha256Ctx() { reset(); }

    void reset() {
        h_[0] = 0x6a09e667u; h_[1] = 0xbb67ae85u; h_[2] = 0x3c6ef372u; h_[3] = 0xa54ff53au;
        h_[4] = 0x510e527fu; h_[5] = 0x9b05688cu; h_[6] = 0x1f83d9abu; h_[7] = 0x5be0cd19u;
        total_bytes_ = 0;
        buf_len_ = 0;
    }

    void update(const uint8_t* data, size_t len) {
        total_bytes_ += static_cast<uint64_t>(len);
        size_t offset = 0;
        if (buf_len_ > 0) {
            const size_t take = std::min(64u - buf_len_, len);
            std::memcpy(buf_ + buf_len_, data, take);
            buf_len_ += take;
            offset += take;
            if (buf_len_ == 64) {
                compress(buf_);
                buf_len_ = 0;
            }
        }
        while (offset + 64 <= len) {
            compress(data + offset);
            offset += 64;
        }
        if (offset < len) {
            buf_len_ = len - offset;
            std::memcpy(buf_, data + offset, buf_len_);
        }
    }

    std::string final_hex() {
        const uint64_t total_bits = total_bytes_ * 8ull;
        uint8_t pad[72]{};
        pad[0] = 0x80u;
        const size_t pad_len = (buf_len_ < 56) ? (56u - buf_len_) : (120u - buf_len_);
        update(pad, pad_len);
        uint8_t len_be[8]{};
        for (int i = 0; i < 8; ++i) {
            len_be[i] = static_cast<uint8_t>((total_bits >> (56 - 8 * i)) & 0xFFu);
        }
        update(len_be, 8);

        static constexpr char kHex[] = "0123456789abcdef";
        std::string out(64, '0');
        for (int i = 0; i < 8; ++i) {
            for (int b = 0; b < 4; ++b) {
                const uint8_t v = static_cast<uint8_t>((h_[i] >> (24 - 8 * b)) & 0xFFu);
                out[static_cast<size_t>(i * 8 + b * 2)]     = kHex[v >> 4];
                out[static_cast<size_t>(i * 8 + b * 2 + 1)] = kHex[v & 0x0Fu];
            }
        }
        return out;
    }

private:
    static inline uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

    void compress(const uint8_t block[64]) {
        static constexpr uint32_t kK[64] = {
            0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
            0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
            0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
            0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
            0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
            0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
            0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
            0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
        };
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
                   (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
        uint32_t e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t t1 = h + S1 + ch + kK[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d;
        h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
    }

    uint32_t h_[8]{};
    uint64_t total_bytes_ = 0;
    uint8_t buf_[64]{};
    size_t buf_len_ = 0;
};

bool path_is_inside_root(const fs::path& candidate, const fs::path& canonical_root) {
    std::error_code ec;
    const fs::path norm = fs::weakly_canonical(candidate, ec);
    if (ec) return false;
    auto rit = canonical_root.begin();
    auto cit = norm.begin();
    for (; rit != canonical_root.end(); ++rit, ++cit) {
        if (cit == norm.end() || *rit != *cit) return false;
    }
    return true;
}

/* C-ABI trampolines */
void capi_get_status(ArkPlatformBridgeStatus* out) {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return;
    const auto st = svc->status();
    out->jni_bridge_available = st.jni_bridge_available ? 1 : 0;
    out->zlib_deflate_available = st.zlib_deflate_available ? 1 : 0;
    out->pending_requests = st.pending_requests;
    copy_cstr(st.store_root, out->store_root, sizeof(out->store_root));
    copy_cstr(st.staging_root, out->staging_root, sizeof(out->staging_root));
}

uint64_t capi_show_alert(const char* mod, const char* title, const char* msg, const char* ok_lbl,
                         ArkDialogResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->show_alert(mod ? mod : "", title ? title : "", msg ? msg : "", ok_lbl ? ok_lbl : "OK",
                           [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                               if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                           });
}

uint64_t capi_show_confirm(const char* mod, const char* title, const char* msg,
                           const char* ok_lbl, const char* cancel_lbl,
                           ArkDialogResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->show_confirm(mod ? mod : "", title ? title : "", msg ? msg : "",
                             ok_lbl ? ok_lbl : "OK", cancel_lbl ? cancel_lbl : "Cancel",
                             [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                                 if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                             });
}

uint64_t capi_show_text_input(const char* mod, const char* title, const char* hint, const char* init,
                              const char* ok_lbl, const char* cancel_lbl,
                              ArkDialogResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->show_text_input(mod ? mod : "", title ? title : "", hint ? hint : "", init ? init : "",
                                ok_lbl ? ok_lbl : "OK", cancel_lbl ? cancel_lbl : "Cancel",
                                [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                                    if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                                });
}

uint64_t capi_pick_directory(const char* mod, ArkPickerResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->pick_directory(mod ? mod : "",
                               [cb, ud](uint64_t id, bool ok, const std::string& p, const std::string& e) {
                                   if (cb) cb(id, ok ? 1 : 0, p.c_str(), e.c_str(), ud);
                               });
}

uint64_t capi_pick_file(const char* mod, const char* mime, ArkPickerResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->pick_file(mod ? mod : "", mime ? mime : "*/*",
                          [cb, ud](uint64_t id, bool ok, const std::string& p, const std::string& e) {
                              if (cb) cb(id, ok ? 1 : 0, p.c_str(), e.c_str(), ud);
                          });
}

uint64_t capi_export_file_to_directory(const char* mod, const char* src_path,
                                       const char* suggested_name, const char* mime_type,
                                       ArkPickerResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->export_file_to_directory(
        mod ? mod : "",
        src_path ? src_path : "",
        suggested_name ? suggested_name : "",
        mime_type ? mime_type : "application/octet-stream",
        [cb, ud](uint64_t id, bool ok, const std::string& p, const std::string& e) {
            if (cb) cb(id, ok ? 1 : 0, p.c_str(), e.c_str(), ud);
        });
}

int32_t capi_extract_zip_secure(const char* zip_path, const char* dest_dir,
                                uint32_t* out_files, uint64_t* out_bytes,
                                char* out_err, size_t out_err_cap) {
    if (!zip_path || !dest_dir) {
        copy_cstr("invalid path", out_err, out_err_cap);
        return 0;
    }
    const auto r = PlatformBridgeService::extract_zip_secure(zip_path, dest_dir);
    if (out_files) *out_files = r.file_count;
    if (out_bytes) *out_bytes = r.total_bytes;
    if (!r.ok) copy_cstr(r.error, out_err, out_err_cap);
    return r.ok ? 1 : 0;
}

int32_t capi_sha256_file(const char* path, char out_hex[65], char* out_err, size_t out_err_cap) {
    if (!path || !out_hex) return 0;
    std::string err;
    auto h = PlatformBridgeService::sha256_file(path, &err);
    if (!h) {
        copy_cstr(err, out_err, out_err_cap);
        return 0;
    }
    std::memcpy(out_hex, h->c_str(), 65);
    return 1;
}

void fill_c_record(const AssetStoreRecord& src, ArkAssetStoreRecord* dst) {
    if (!dst) return;
    std::memset(dst, 0, sizeof(*dst));
    copy_cstr(src.ns, dst->ns, sizeof(dst->ns));
    copy_cstr(src.item_id, dst->item_id, sizeof(dst->item_id));
    copy_cstr(src.revision, dst->revision, sizeof(dst->revision));
    copy_cstr(src.sha256, dst->sha256, sizeof(dst->sha256));
    copy_cstr(src.root_dir, dst->root_dir, sizeof(dst->root_dir));
    dst->file_count = src.file_count;
    dst->total_bytes = src.total_bytes;
}

int32_t capi_store_commit(const char* ns, const char* item_id, const char* staged_dir,
                          ArkAssetStoreRecord* out_rec, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !ns || !item_id || !staged_dir) return 0;
    std::string err;
    auto rec = svc->store_commit(ns, item_id, staged_dir, &err);
    if (!rec) {
        copy_cstr(err, out_err, out_err_cap);
        return 0;
    }
    fill_c_record(*rec, out_rec);
    return 1;
}

int32_t capi_store_get(const char* ns, const char* item_id, ArkAssetStoreRecord* out_rec) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !ns || !item_id) return 0;
    auto rec = svc->store_get(ns, item_id);
    if (!rec) return 0;
    fill_c_record(*rec, out_rec);
    return 1;
}

int32_t capi_store_delete(const char* ns, const char* item_id, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !ns || !item_id) return 0;
    std::string err;
    const bool ok = svc->store_delete(ns, item_id, &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

uint32_t capi_store_gc(const char* ns, const char* item_id) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    return (svc && ns && item_id) ? svc->store_gc(ns, item_id) : 0;
}

void capi_unregister_mod(const char* mod) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (svc && mod) svc->unregister_mod(mod);
}

uint64_t capi_show_form(const char* mod, const char* title, const char* message,
                        const ArkFormFieldSpec* fields, size_t field_count,
                        const char* ok_lbl, const char* cancel_lbl,
                        ArkDialogResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    std::vector<FormFieldSpec> vec;
    const size_t n = std::min<size_t>(field_count, 16u);
    if (fields && n > 0) {
        vec.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            FormFieldSpec f;
            f.key = fields[i].key ? fields[i].key : "";
            f.label = fields[i].label ? fields[i].label : f.key;
            f.hint = fields[i].hint ? fields[i].hint : "";
            f.initial_value = fields[i].initial_value ? fields[i].initial_value : "";
            f.is_password = (fields[i].is_password != 0);
            if (!f.key.empty()) vec.push_back(std::move(f));
        }
    }
    return svc->show_form(mod ? mod : "", title ? title : "", message ? message : "", vec,
                          ok_lbl ? ok_lbl : "OK", cancel_lbl ? cancel_lbl : "Cancel",
                          [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                              if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                          });
}

int32_t capi_show_toast(const char* message, int32_t long_duration) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !message) return 0;
    return svc->show_toast(message, long_duration != 0) ? 1 : 0;
}

uint64_t capi_process_image(const char* mod,
                            const ArkImageProcessSpec* spec,
                            ArkImageResultFn cb,
                            void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !spec || spec->struct_size < sizeof(ArkImageProcessSpec) ||
        !spec->src_path || !spec->dst_path) {
        return 0;
    }
    ImageProcessSpec s;
    s.src_path = spec->src_path;
    s.dst_path = spec->dst_path;
    s.width = spec->width;
    s.height = spec->height;
    if (spec->fit && spec->fit[0]) s.fit = spec->fit;
    if (spec->format && spec->format[0]) s.format = spec->format;
    if (spec->quality > 0) s.quality = spec->quality;
    if (spec->bg_color && spec->bg_color[0]) s.bg_color = spec->bg_color;
    if (spec->max_input_pixels > 0) s.max_input_pixels = spec->max_input_pixels;
    return svc->process_image(mod ? mod : "", s, [cb, ud](uint64_t id, const ImageProcessResult& r) {
        if (cb) cb(id, r.ok ? 1 : 0, r.width, r.height, r.bytes, r.error.c_str(), ud);
    });
}

uint64_t capi_render_placeholder_cover(const char* mod,
                                       const ArkPlaceholderCoverSpec* spec,
                                       ArkImageResultFn cb,
                                       void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !spec || spec->struct_size < sizeof(ArkPlaceholderCoverSpec) || !spec->dst_path) {
        return 0;
    }
    PlaceholderCoverSpec s;
    s.dst_path = spec->dst_path;
    if (spec->title) s.title = spec->title;
    if (spec->subtitle) s.subtitle = spec->subtitle;
    if (spec->width > 0) s.width = spec->width;
    if (spec->height > 0) s.height = spec->height;
    if (spec->bg_top_color && spec->bg_top_color[0]) s.bg_top_color = spec->bg_top_color;
    if (spec->bg_bottom_color && spec->bg_bottom_color[0]) s.bg_bottom_color = spec->bg_bottom_color;
    if (spec->accent_color && spec->accent_color[0]) s.accent_color = spec->accent_color;
    if (spec->style && spec->style[0]) s.style = spec->style;
    return svc->render_placeholder_cover(mod ? mod : "", s, [cb, ud](uint64_t id, const ImageProcessResult& r) {
        if (cb) cb(id, r.ok ? 1 : 0, r.width, r.height, r.bytes, r.error.c_str(), ud);
    });
}

int32_t capi_ed25519_verify_hex(const char* sig_hex, const char* msg, size_t msg_len, const char* pubkey_hex) {
    if (!sig_hex || !pubkey_hex || (!msg && msg_len > 0)) return 0;
    return PlatformBridgeService::ed25519_verify_hex(
               sig_hex, std::string_view(msg ? msg : "", msg_len), pubkey_hex)
               ? 1
               : 0;
}

int32_t capi_get_host_app_info(ArkHostAppInfo* out_info) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !out_info) return 0;
    return svc->get_host_app_info(*out_info) ? 1 : 0;
}

int32_t capi_copy_text_to_clipboard(const char* text, size_t len, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || (!text && len > 0)) {
        copy_cstr("Clipboard bridge unavailable", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->copy_text_to_clipboard(std::string(text ? text : "", len), &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_share_file(const char* file_path, const char* mime_type, const char* title,
                        char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !file_path || !file_path[0]) {
        copy_cstr("Invalid share file path", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->share_file(file_path, mime_type ? mime_type : "*/*", title ? title : "", &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_open_url(const char* url, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !url || !url[0]) {
        copy_cstr("Invalid URL", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->open_url(url, &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_collect_platform_diagnostics(const char* session_dir, int64_t prev_pid,
                                          int64_t prev_start_ms, int64_t cur_start_ms,
                                          int32_t* out_prev_crash, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !session_dir || !session_dir[0]) {
        copy_cstr("Invalid diagnostics session directory", out_err, out_err_cap);
        return 0;
    }
    bool prev_crash = false;
    std::string err;
    const bool ok = svc->collect_platform_diagnostics(session_dir, prev_pid, prev_start_ms,
                                                      cur_start_ms, prev_crash, &err);
    if (out_prev_crash) *out_prev_crash = prev_crash ? 1 : 0;
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

uint64_t capi_repackage_and_install_update(const char* owner_mod_id,
                                           const char* spec_json,
                                           ArkPackageUpdateProgressFn on_progress,
                                           ArkPackageUpdateResultFn on_complete,
                                           void* user_data) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !spec_json || !spec_json[0]) return 0;
    return svc->repackage_and_install_update(
        owner_mod_id ? owner_mod_id : "",
        spec_json,
        [on_progress, user_data](uint64_t id, uint32_t pct, const std::string& stage) {
            if (on_progress) on_progress(id, pct, stage.c_str(), user_data);
        },
        [on_complete, user_data](uint64_t id, bool ok, const std::string& path, const std::string& msg) {
            if (on_complete) on_complete(id, ok ? 1 : 0, path.c_str(), msg.c_str(), user_data);
        });
}

int32_t capi_get_safe_area_insets(ArkSafeAreaInsets* out_insets) {
    if (!out_insets) return 0;
    std::memset(out_insets, 0, sizeof(*out_insets));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    const auto insets = svc->get_safe_area_insets();
    out_insets->top = insets.top;
    out_insets->bottom = insets.bottom;
    out_insets->left = insets.left;
    out_insets->right = insets.right;
    return 1;
}

struct RgbaColor {
    uint8_t r = 0, g = 0, b = 0, a = 255;
};

RgbaColor parse_hex_color(std::string_view hex, RgbaColor fallback) noexcept {
    if (!hex.empty() && hex.front() == '#') hex.remove_prefix(1);
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    auto byte_at = [&](size_t pos, uint8_t& out) -> bool {
        int hi = nib(hex[pos]);
        int lo = nib(hex[pos + 1]);
        if (hi < 0 || lo < 0) return false;
        out = static_cast<uint8_t>((hi << 4) | lo);
        return true;
    };
    RgbaColor c = fallback;
    if (hex.size() == 6 || hex.size() == 8) {
        if (!byte_at(0, c.r) || !byte_at(2, c.g) || !byte_at(4, c.b)) return fallback;
        c.a = 255;
        if (hex.size() == 8 && !byte_at(6, c.a)) return fallback;
        return c;
    }
    return fallback;
}

void push_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void write_png_chunk(std::vector<uint8_t>& out, const char type[4], const uint8_t* data, size_t len) {
    push_be32(out, static_cast<uint32_t>(len));
    const size_t type_pos = out.size();
    out.insert(out.end(), type, type + 4);
    if (data && len > 0) out.insert(out.end(), data, data + len);
    const uint32_t crc = core::crc32_compute(out.data() + type_pos, 4 + len);
    push_be32(out, crc);
}

bool write_uncompressed_rgba_png(const std::string& dst_path,
                                 int32_t width,
                                 int32_t height,
                                 const std::vector<uint8_t>& rgba,
                                 uint64_t* out_bytes,
                                 std::string* out_error) {
    if (width <= 0 || height <= 0 ||
        rgba.size() != static_cast<size_t>(width) * static_cast<size_t>(height) * 4u) {
        if (out_error) *out_error = "Invalid RGBA buffer dimensions";
        return false;
    }
    const size_t row_bytes = static_cast<size_t>(width) * 4u;
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(height) * (row_bytes + 1u));
    for (int32_t y = 0; y < height; ++y) {
        raw.push_back(0u); /* filter type 0 (None) */
        const size_t off = static_cast<size_t>(y) * row_bytes;
        raw.insert(raw.end(), rgba.begin() + static_cast<ptrdiff_t>(off),
                   rgba.begin() + static_cast<ptrdiff_t>(off + row_bytes));
    }

    /* Adler-32 over unfiltered scanlines */
    uint32_t s1 = 1u, s2 = 0u;
    for (uint8_t b : raw) {
        s1 = (s1 + b) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    const uint32_t adler = (s2 << 16) | s1;

    /* Valid zlib stream using stored deflate blocks (0..65535B per block) */
    std::vector<uint8_t> zstream;
    zstream.reserve(raw.size() + (raw.size() / 65535u + 1u) * 5u + 6u);
    zstream.push_back(0x78u);
    zstream.push_back(0x01u);
    size_t pos = 0;
    while (pos < raw.size()) {
        const size_t chunk = std::min<size_t>(65535u, raw.size() - pos);
        const bool is_final = (pos + chunk == raw.size());
        zstream.push_back(is_final ? 0x01u : 0x00u);
        const uint16_t len16 = static_cast<uint16_t>(chunk);
        const uint16_t nlen16 = static_cast<uint16_t>(~len16);
        zstream.push_back(static_cast<uint8_t>(len16 & 0xFFu));
        zstream.push_back(static_cast<uint8_t>((len16 >> 8) & 0xFFu));
        zstream.push_back(static_cast<uint8_t>(nlen16 & 0xFFu));
        zstream.push_back(static_cast<uint8_t>((nlen16 >> 8) & 0xFFu));
        zstream.insert(zstream.end(), raw.begin() + static_cast<ptrdiff_t>(pos),
                       raw.begin() + static_cast<ptrdiff_t>(pos + chunk));
        pos += chunk;
    }
    push_be32(zstream, adler);

    static constexpr uint8_t kSig[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    std::vector<uint8_t> png(kSig, kSig + 8);
    std::vector<uint8_t> ihdr;
    push_be32(ihdr, static_cast<uint32_t>(width));
    push_be32(ihdr, static_cast<uint32_t>(height));
    ihdr.push_back(8u); /* bit depth */
    ihdr.push_back(6u); /* RGBA */
    ihdr.push_back(0u); /* compression */
    ihdr.push_back(0u); /* filter */
    ihdr.push_back(0u); /* interlace */
    write_png_chunk(png, "IHDR", ihdr.data(), ihdr.size());
    write_png_chunk(png, "IDAT", zstream.data(), zstream.size());
    write_png_chunk(png, "IEND", nullptr, 0);

    std::error_code ec;
    const fs::path dst = core::path_from_utf8(dst_path);
    if (dst.has_parent_path()) fs::create_directories(dst.parent_path(), ec);
    const fs::path tmp = core::path_from_utf8(dst_path + ".tmp");
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs || !ofs.write(reinterpret_cast<const char*>(png.data()),
                               static_cast<std::streamsize>(png.size()))) {
            fs::remove(tmp, ec);
            if (out_error) *out_error = "Failed to write output PNG file";
            return false;
        }
    }
    fs::rename(tmp, dst, ec);
    if (ec) {
        fs::copy_file(tmp, dst, fs::copy_options::overwrite_existing, ec);
        fs::remove(tmp, ec);
        if (ec) {
            if (out_error) *out_error = "Failed to finalize output PNG file";
            return false;
        }
    }
    if (out_bytes) *out_bytes = static_cast<uint64_t>(png.size());
    return true;
}

ImageProcessResult render_placeholder_cover_host(const PlaceholderCoverSpec& spec) {
    ImageProcessResult res;
    const int32_t w = std::clamp(spec.width > 0 ? spec.width : 272, 16, 4096);
    const int32_t h = std::clamp(spec.height > 0 ? spec.height : 360, 16, 4096);
    const RgbaColor top = parse_hex_color(spec.bg_top_color, {42, 36, 64, 255});
    const RgbaColor bot = parse_hex_color(spec.bg_bottom_color, {20, 17, 36, 255});
    const RgbaColor acc = parse_hex_color(spec.accent_color, {154, 124, 255, 255});

    std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 255u);
    const int32_t inset = std::max<int32_t>(4, std::min(w, h) / 24);
    const int32_t stroke = std::max<int32_t>(2, std::min(w, h) / 90);
    for (int32_t y = 0; y < h; ++y) {
        const float t = (h > 1) ? (static_cast<float>(y) / static_cast<float>(h - 1)) : 0.0f;
        const uint8_t gr = static_cast<uint8_t>(top.r + (bot.r - top.r) * t);
        const uint8_t gg = static_cast<uint8_t>(top.g + (bot.g - top.g) * t);
        const uint8_t gb = static_cast<uint8_t>(top.b + (bot.b - top.b) * t);
        for (int32_t x = 0; x < w; ++x) {
            const bool in_border =
                (x >= inset && x < w - inset && y >= inset && y < h - inset) &&
                (x < inset + stroke || x >= w - inset - stroke ||
                 y < inset + stroke || y >= h - inset - stroke);
            const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            rgba[idx + 0] = in_border ? acc.r : gr;
            rgba[idx + 1] = in_border ? acc.g : gg;
            rgba[idx + 2] = in_border ? acc.b : gb;
            rgba[idx + 3] = 255u;
        }
    }

    uint64_t bytes = 0;
    std::string err;
    if (!write_uncompressed_rgba_png(spec.dst_path, w, h, rgba, &bytes, &err)) {
        res.error = std::move(err);
        return res;
    }
    res.ok = true;
    res.width = w;
    res.height = h;
    res.bytes = bytes;
    return res;
}

PlatformBridgeService::UpdateResult build_portable_update(
    const std::string& spec_json, const PlatformBridgeService::UpdateProgress& progress) {
    auto parsed = core::json::parse(spec_json);
    if (!parsed || !parsed->is_obj()) {
        return {false, {}, "Invalid repackage spec JSON"};
    }
    const auto* mode_v = parsed->find("mode");
    const std::string mode = mode_v ? mode_v->as_str() : "";
    if (mode == "ios_ipa") {
        data::IosIpaRepackageRequest req;
        if (const auto* v = parsed->find("source_path")) req.bundle_dir = v->as_str();
        if (const auto* v = parsed->find("app_dir_name")) req.app_dir_name = v->as_str();
        if (const auto* v = parsed->find("executable_name")) req.executable_name = v->as_str();
        if (const auto* v = parsed->find("output_path")) req.output_ipa_path = v->as_str();
        if (const auto* rep = parsed->find("replacements"); rep && rep->is_arr()) {
            for (const auto& item : *rep->as_arr()) {
                if (!item.is_obj()) continue;
                const auto* ap = item.find("arc_path");
                const auto* sp = item.find("src_path");
                if (ap && sp && !ap->as_str().empty() && !sp->as_str().empty()) {
                    req.replacements[ap->as_str()] = sp->as_str();
                }
            }
        }
        const auto result = data::repackage_ios_app_bundle_to_ipa(req, progress);
        return {result.ok, result.output_path, result.ok ? "Unsigned IPA generated" : result.error};
    }
    return {false, {}, "Native package updater bridge unavailable on this host"};
}

} // namespace

PlatformBridgeService::PlatformBridgeService(std::string store_root,
                                             std::string staging_root,
                                             core::ILogger* logger,
                                             MainThreadDispatcher* main_thread,
                                             std::string data_root,
                                             UpdateBuilder build_update)
    : store_root_(std::move(store_root)),
      staging_root_(std::move(staging_root)),
      data_root_(std::move(data_root)),
      logger_(logger),
      dispatcher_owner_("ark:platform_bridge#" + std::to_string(next_platform_bridge_seq())),
      alive_(std::make_shared<std::atomic<bool>>(true)),
      build_update_(build_update ? std::move(build_update) : build_portable_update) {
    if (main_thread) {
        dispatcher_.store(main_thread, std::memory_order_release);
    } else {
        owned_dispatcher_ = std::make_unique<MainThreadDispatcher>(
            MainThreadDispatcher::kDefaultMaxQueueSize, logger_);
        dispatcher_.store(owned_dispatcher_.get(), std::memory_order_release);
    }
    c_api_ = idl::make_ArkPlatformBridgeAPI(
        &capi_get_status,
        &capi_show_alert,
        &capi_show_confirm,
        &capi_show_text_input,
        &capi_pick_directory,
        &capi_pick_file,
        &capi_extract_zip_secure,
        &capi_sha256_file,
        &capi_store_commit,
        &capi_store_get,
        &capi_store_delete,
        &capi_store_gc,
        &capi_unregister_mod,
        &capi_show_form,
        &capi_show_toast,
        &capi_process_image,
        &capi_render_placeholder_cover,
        &capi_ed25519_verify_hex,
        &capi_get_host_app_info,
        &capi_copy_text_to_clipboard,
        &capi_share_file,
        &capi_open_url,
        &capi_collect_platform_diagnostics,
        &capi_repackage_and_install_update,
        &capi_get_safe_area_insets,
        &capi_export_file_to_directory);
}

PlatformBridgeService::~PlatformBridgeService() {
    shutdown();
}

void PlatformBridgeService::shutdown() {
    if (!alive_->exchange(false, std::memory_order_acq_rel)) return;
    callback_guard_.reset();
    active_guard_.reset();
    std::vector<std::future<void>> workers;
    decltype(pending_dialogs_) dialogs;
    decltype(pending_pickers_) pickers;
    decltype(pending_images_) images;
    decltype(pending_updates_) updates;
    decltype(store_watches_) watches;
    {
        std::lock_guard lock(mutex_);
        workers.swap(update_workers_);
        dialogs.swap(pending_dialogs_);
        pickers.swap(pending_pickers_);
        images.swap(pending_images_);
        updates.swap(pending_updates_);
        watches.swap(store_watches_);
        store_watch_count_.store(0, std::memory_order_release);
    }
    // Release captured script references on the main thread, outside mutex_.
    dialogs.clear();
    pickers.clear();
    images.clear();
    updates.clear();
    watches.clear();
    // A worker may still be posting its final result. Never wait under mutex_.
    for (auto& worker : workers) worker.wait();
    if (auto* d = active_dispatcher()) {
        d->cancel_for_owner(dispatcher_owner_);
    }
}

void PlatformBridgeService::bind_main_thread(MainThreadDispatcher* main_thread) {
    if (auto* prev = active_dispatcher(); prev && prev != main_thread) {
        prev->cancel_for_owner(dispatcher_owner_);
    }
    if (main_thread) {
        dispatcher_.store(main_thread, std::memory_order_release);
    } else {
        if (!owned_dispatcher_) {
            owned_dispatcher_ = std::make_unique<MainThreadDispatcher>(
                MainThreadDispatcher::kDefaultMaxQueueSize, logger_);
        }
        dispatcher_.store(owned_dispatcher_.get(), std::memory_order_release);
    }
}

MainThreadDispatcher* PlatformBridgeService::active_dispatcher() noexcept {
    return dispatcher_.load(std::memory_order_acquire);
}

void PlatformBridgeService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "PlatformBridge", msg);
}

void PlatformBridgeService::bind_jni_dispatch(JniDispatch dispatch) {
    if (!alive_->load(std::memory_order_acquire)) return;
    callback_guard_.bind(this);
    bool bt = false, bb = false, bk = false;
    bool has_key_handler = false;
    std::function<void(bool, bool, bool)> block_fn;
    std::function<void(bool)> fwd_fn;
    {
        std::lock_guard lock(mutex_);
        jni_ = std::move(dispatch);
        jni_available_ = static_cast<bool>(jni_.show_alert || jni_.pick_directory || jni_.pick_file ||
                                           jni_.export_file_to_directory ||
                                           jni_.show_toast || jni_.process_image);
        bt = window_block_touch_;
        bb = window_block_back_;
        bk = window_block_keyboard_;
        has_key_handler = static_cast<bool>(key_event_handler_);
        block_fn = jni_.set_window_input_block;
        fwd_fn = jni_.set_key_forwarding_enabled;
    }
    if (block_fn && (bt || bb || bk)) block_fn(bt, bb, bk);
    if (fwd_fn && has_key_handler) fwd_fn(true);
}

bool PlatformBridgeService::export_to_mod_bus(core::ModBus& bus) {
    if (!alive_->load(std::memory_order_acquire)) return false;
    active_guard_.bind(this);
    return idl::export_api(bus, c_api_);
}

bool PlatformBridgeService::is_valid_store_token(std::string_view token) noexcept {
    if (token.empty() || token.size() > 96) return false;
    for (unsigned char c : token) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    if (token == "." || token == ".." || token.find("..") != std::string_view::npos) return false;
    return true;
}

bool PlatformBridgeService::is_safe_relative_entry_path(std::string_view rel_path) noexcept {
    return SecureZipExtractor::is_safe_relative_entry_path(rel_path);
}

bool PlatformBridgeService::is_blocked_executable_filename(std::string_view name) noexcept {
    return SecureZipExtractor::is_blocked_executable_filename(name);
}

bool PlatformBridgeService::has_blocked_binary_magic(const uint8_t* data, size_t len) noexcept {
    return SecureZipExtractor::has_blocked_binary_magic(data, len);
}

std::string PlatformBridgeService::sha256_bytes(const void* data, size_t len) {
    Sha256Ctx ctx;
    if (data && len > 0) ctx.update(static_cast<const uint8_t*>(data), len);
    return ctx.final_hex();
}

std::optional<std::string> PlatformBridgeService::sha256_file(const std::string& path, std::string* out_error) {
    std::ifstream ifs(core::path_from_utf8(path), std::ios::binary);
    if (!ifs.is_open()) {
        if (out_error) *out_error = "Failed to open file for SHA-256: " + path;
        return std::nullopt;
    }
    Sha256Ctx ctx;
    std::vector<uint8_t> buf(65536);
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const auto got = static_cast<size_t>(ifs.gcount());
        if (got > 0) ctx.update(buf.data(), got);
    }
    if (ifs.bad()) {
        if (out_error) *out_error = "I/O error hashing file: " + path;
        return std::nullopt;
    }
    return ctx.final_hex();
}

ZipExtractResult PlatformBridgeService::extract_zip_secure(const std::string& zip_path,
                                                           const std::string& dest_dir) {
    const auto r = SecureZipExtractor::extract(zip_path, dest_dir);
    return ZipExtractResult{r.ok, r.file_count, r.total_bytes, r.error};
}

bool PlatformBridgeService::copy_import_file(const std::string& src_path,
                                             const std::string& dst_path,
                                             std::string* out_error) const {
    constexpr uint64_t kMaxImportCopyBytes = 256ull * 1024ull * 1024ull;
    auto fail = [&](std::string_view msg) {
        if (out_error) *out_error = msg;
        return false;
    };
    if (src_path.empty() || dst_path.empty() ||
        src_path.find('\0') != std::string::npos || dst_path.find('\0') != std::string::npos) {
        return fail("Invalid source or destination path");
    }
    const fs::path src_fs = core::path_from_utf8(src_path);
    const fs::path dst_fs = core::path_from_utf8(dst_path);
    const std::string src_name = core::path_to_generic_utf8(src_fs.filename());
    const std::string dst_name = core::path_to_generic_utf8(dst_fs.filename());
    if (src_name.empty() || dst_name.empty() ||
        is_blocked_executable_filename(src_name) || is_blocked_executable_filename(dst_name)) {
        return fail("Blocked executable filename in import copy");
    }

    std::error_code ec;
    const auto src_st = fs::symlink_status(src_fs, ec);
    if (ec || fs::is_symlink(src_st) || !fs::is_regular_file(src_st)) {
        return fail("Source file unavailable or symlink");
    }
    const uint64_t src_size = fs::file_size(src_fs, ec);
    if (ec || src_size > kMaxImportCopyBytes) {
        return fail("Source file exceeds 256 MiB import copy limit");
    }

    const auto dst_st = fs::symlink_status(dst_fs, ec);
    if (!ec && fs::exists(dst_st)) {
        if (fs::is_symlink(dst_st) || fs::is_directory(dst_st)) {
            return fail("Destination path must not be a symlink or directory");
        }
        std::error_code eq_ec;
        if (fs::equivalent(src_fs, dst_fs, eq_ec) && !eq_ec) {
            return true;
        }
    }

    std::ifstream ifs(src_fs, std::ios::binary);
    if (!ifs.is_open()) {
        return fail("Failed to open source file");
    }
    uint8_t head[4]{};
    ifs.read(reinterpret_cast<char*>(head), 4);
    const auto head_got = static_cast<size_t>(ifs.gcount());
    if (has_blocked_binary_magic(head, head_got)) {
        return fail("Blocked executable binary magic");
    }
    ifs.clear();
    ifs.seekg(0, std::ios::beg);

    ec.clear();
    if (dst_fs.has_parent_path()) {
        fs::create_directories(dst_fs.parent_path(), ec);
        if (ec) return fail("Failed to create destination parent directories");
    }

    const fs::path tmp_fs = core::path_from_utf8(
        dst_path + ".ark_copy_" + std::to_string(next_platform_bridge_seq()) + ".tmp");
    {
        std::ofstream ofs(tmp_fs, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return fail("Failed to create temporary destination file");
        }
        std::vector<char> buf(65536);
        while (ifs) {
            ifs.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            const auto got = ifs.gcount();
            if (got > 0) {
                ofs.write(buf.data(), got);
                if (!ofs) {
                    ofs.close();
                    fs::remove(tmp_fs, ec);
                    return fail("Write error during import file copy");
                }
            }
        }
        if (ifs.bad()) {
            ofs.close();
            fs::remove(tmp_fs, ec);
            return fail("Read error during import file copy");
        }
        ofs.flush();
        if (!ofs) {
            ofs.close();
            fs::remove(tmp_fs, ec);
            return fail("Flush error during import file copy");
        }
    }

    ec.clear();
    fs::rename(tmp_fs, dst_fs, ec);
    if (ec) {
        std::error_code cp_ec;
        fs::copy_file(tmp_fs, dst_fs, fs::copy_options::overwrite_existing, cp_ec);
        std::error_code rm_ec;
        fs::remove(tmp_fs, rm_ec);
        if (cp_ec) {
            return fail("Failed to finalize copied file: " + cp_ec.message());
        }
    }
    return true;
}

std::optional<AssetStoreRecord> PlatformBridgeService::store_commit(std::string_view ns,
                                                                    std::string_view item_id,
                                                                    const std::string& staged_dir,
                                                                    std::string* out_error) {
    if (!is_valid_store_token(ns) || !is_valid_store_token(item_id)) {
        if (out_error) *out_error = "Invalid asset store namespace or item_id";
        return std::nullopt;
    }
    std::error_code ec;
    const fs::path staged_fs = core::path_from_utf8(staged_dir);
    if (store_root_.empty() || !fs::is_directory(staged_fs, ec)) {
        if (out_error) *out_error = "Invalid store root or staged directory";
        return std::nullopt;
    }

    /* 1. Walk staged_dir safely, reject symlinks/executables/ELF/DEX, compute per-file SHA-256 */
    struct StagedFile {
        std::string rel;
        fs::path src;
        std::string sha256;
        uint64_t size = 0;
    };
    std::vector<StagedFile> files;
    const fs::path src_root = fs::weakly_canonical(staged_fs, ec);
    if (ec) {
        if (out_error) *out_error = "Cannot canonicalize staged directory";
        return std::nullopt;
    }

    for (auto it = fs::recursive_directory_iterator(src_root, fs::directory_options::none, ec);
         !ec && it != fs::recursive_directory_iterator(); ++it) {
        if (it.depth() > 10) {
            if (out_error) *out_error = "Staged directory exceeds max depth";
            return std::nullopt;
        }
        const auto st = it->symlink_status(ec);
        if (ec || fs::is_symlink(st)) {
            if (out_error) *out_error = "Symlinks are forbidden in staged assets";
            return std::nullopt;
        }
        if (!fs::is_regular_file(st)) continue;
        if (files.size() >= 4096) {
            if (out_error) *out_error = "Staged asset exceeds 4096 file limit";
            return std::nullopt;
        }

        const std::string rel = core::path_to_generic_utf8(fs::relative(it->path(), src_root, ec));
        if (ec || rel == ".ark_manifest.sha256" || !is_safe_relative_entry_path(rel) ||
            is_blocked_executable_filename(rel)) {
            if (out_error) *out_error = "Blocked or unsafe file in staged assets: " + rel;
            return std::nullopt;
        }

        uint8_t head[4]{};
        {
            std::ifstream hfs(it->path(), std::ios::binary);
            hfs.read(reinterpret_cast<char*>(head), 4);
            const auto got = static_cast<size_t>(hfs.gcount());
            if (has_blocked_binary_magic(head, got)) {
                if (out_error) *out_error = "Blocked ELF/DEX binary payload: " + rel;
                return std::nullopt;
            }
        }

        std::string herr;
        auto digest = sha256_file(core::path_to_utf8(it->path()), &herr);
        if (!digest) {
            if (out_error) *out_error = herr;
            return std::nullopt;
        }
        const uint64_t fsz = fs::file_size(it->path(), ec);
        files.push_back(StagedFile{rel, it->path(), *digest, fsz});
    }

    if (ec || files.empty()) {
        if (out_error) *out_error = "Staged directory contains no regular files";
        return std::nullopt;
    }

    std::sort(files.begin(), files.end(),
              [](const StagedFile& a, const StagedFile& b) { return a.rel < b.rel; });

    std::ostringstream manifest;
    uint64_t total_bytes = 0;
    for (const auto& f : files) {
        manifest << f.sha256 << "  " << f.size << "  " << f.rel << '\n';
        total_bytes += f.size;
    }
    const std::string manifest_str = manifest.str();
    const std::string bundle_sha = sha256_bytes(manifest_str.data(), manifest_str.size());
    const std::string rev = bundle_sha.substr(0, 16);

    /* 2. Materialize into <store_root>/<ns>/<item_id>/rev_<rev>/ */
    const fs::path store_root_fs = core::path_from_utf8(store_root_);
    fs::create_directories(store_root_fs, ec);
    const fs::path item_root = store_root_fs / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
    const fs::path rev_dir   = item_root / ("rev_" + rev);
    fs::create_directories(rev_dir, ec);
    if (ec) {
        if (out_error) *out_error = "Failed to create revision directory";
        return std::nullopt;
    }

    for (const auto& f : files) {
        const fs::path dst = rev_dir / core::path_from_utf8(f.rel);
        fs::create_directories(dst.parent_path(), ec);
        fs::copy_file(f.src, dst, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            if (out_error) *out_error = "Failed to store file: " + f.rel;
            return std::nullopt;
        }
    }

    /* 3. Write revision manifest & atomically switch current.rev */
    {
        std::ofstream mfs(rev_dir / ".ark_manifest.sha256", std::ios::binary | std::ios::trunc);
        mfs << manifest_str;
    }
    {
        const fs::path cur_tmp = item_root / "current.rev.tmp";
        const fs::path cur_dst = item_root / "current.rev";
        std::ofstream cfs(cur_tmp, std::ios::binary | std::ios::trunc);
        cfs << rev << '\n' << bundle_sha << '\n' << files.size() << '\n' << total_bytes << '\n';
        cfs.close();
        fs::rename(cur_tmp, cur_dst, ec);
        if (ec) {
            fs::copy_file(cur_tmp, cur_dst, fs::copy_options::overwrite_existing, ec);
            fs::remove(cur_tmp, ec);
        }
    }

    AssetStoreRecord rec;
    rec.ns = std::string(ns);
    rec.item_id = std::string(item_id);
    rec.revision = rev;
    rec.sha256 = bundle_sha;
    rec.root_dir = core::path_to_utf8(rev_dir);
    rec.file_count = static_cast<uint32_t>(files.size());
    rec.total_bytes = total_bytes;
    return rec;
}

std::optional<AssetStoreRecord> PlatformBridgeService::store_patch_file(std::string_view ns,
                                                                        std::string_view item_id,
                                                                        std::string_view rel_path,
                                                                        const std::string& src_path,
                                                                        std::string* out_error) {
    constexpr uint64_t kMaxPatchFileBytes = 256ull * 1024ull * 1024ull;
    auto fail = [&](std::string_view msg) -> std::optional<AssetStoreRecord> {
        if (out_error) *out_error = msg;
        return std::nullopt;
    };
    if (!is_valid_store_token(ns) || !is_valid_store_token(item_id) || store_root_.empty()) {
        return fail("Invalid asset store namespace, item_id, or store root");
    }
    if (rel_path.empty() || rel_path == ".ark_manifest.sha256" ||
        !is_safe_relative_entry_path(rel_path) || is_blocked_executable_filename(rel_path)) {
        return fail("Blocked or unsafe relative target path");
    }
    const auto cur = store_get(ns, item_id);
    if (!cur) {
        return fail("Asset store item not found");
    }

    std::error_code ec;
    const fs::path store_root_fs = core::path_from_utf8(store_root_);
    const fs::path canon_store = fs::canonical(store_root_fs, ec);
    if (ec) return fail("Cannot canonicalize store root");
    const fs::path cur_root_fs = fs::canonical(core::path_from_utf8(cur->root_dir), ec);
    if (ec || !fs::is_directory(cur_root_fs, ec) || !path_is_inside_root(cur_root_fs, canon_store)) {
        return fail("Current asset revision root is invalid");
    }

    const std::string target_rel = core::path_to_generic_utf8(core::path_from_utf8(rel_path).lexically_normal());
    if (target_rel.empty() || target_rel == ".ark_manifest.sha256" ||
        !is_safe_relative_entry_path(target_rel) || is_blocked_executable_filename(target_rel)) {
        return fail("Normalized target path is unsafe");
    }

    struct PatchedFile {
        std::string rel;
        fs::path src;
        std::string sha256;
        uint64_t size = 0;
    };
    std::vector<PatchedFile> files;

    // 1. Validate optional replacement/new source file first.
    std::optional<PatchedFile> replacement;
    if (!src_path.empty()) {
        if (src_path.find('\0') != std::string::npos) return fail("Invalid source path");
        const fs::path src_fs = core::path_from_utf8(src_path);
        const std::string src_name = core::path_to_generic_utf8(src_fs.filename());
        if (src_name.empty() || is_blocked_executable_filename(src_name)) {
            return fail("Blocked executable source filename");
        }
        const auto st = fs::symlink_status(src_fs, ec);
        if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) {
            return fail("Replacement source file unavailable or symlink");
        }
        const uint64_t fsz = fs::file_size(src_fs, ec);
        if (ec || fsz > kMaxPatchFileBytes) {
            return fail("Replacement file exceeds 256 MiB limit");
        }
        uint8_t head[4]{};
        {
            std::ifstream hfs(src_fs, std::ios::binary);
            hfs.read(reinterpret_cast<char*>(head), 4);
            if (has_blocked_binary_magic(head, static_cast<size_t>(hfs.gcount()))) {
                return fail("Blocked executable binary payload");
            }
        }
        std::string herr;
        auto digest = sha256_file(core::path_to_utf8(src_fs), &herr);
        if (!digest) return fail(herr);
        replacement = PatchedFile{target_rel, src_fs, std::move(*digest), fsz};
    }

    // 2. Collect existing revision files except target_rel and manifest.
    for (auto it = fs::recursive_directory_iterator(cur_root_fs, fs::directory_options::none, ec);
         !ec && it != fs::recursive_directory_iterator(); ++it) {
        if (it.depth() > 10) return fail("Asset revision exceeds max depth");
        const auto st = it->symlink_status(ec);
        if (ec || fs::is_symlink(st)) return fail("Symlinks are forbidden in asset store");
        if (!fs::is_regular_file(st)) continue;
        const std::string rel = core::path_to_generic_utf8(fs::relative(it->path(), cur_root_fs, ec));
        if (ec) return fail("Failed computing relative path");
        if (rel == ".ark_manifest.sha256" || rel == target_rel) continue;
        if (!is_safe_relative_entry_path(rel) || is_blocked_executable_filename(rel)) {
            return fail("Unsafe file in existing asset revision: " + rel);
        }
        if (files.size() >= 4096) return fail("Asset exceeds 4096 file limit");
        std::string herr;
        auto digest = sha256_file(core::path_to_utf8(it->path()), &herr);
        if (!digest) return fail(herr);
        const uint64_t fsz = fs::file_size(it->path(), ec);
        if (ec) return fail("Failed reading existing asset size");
        files.push_back(PatchedFile{rel, it->path(), std::move(*digest), fsz});
    }
    if (ec) return fail("Failed scanning current asset revision");

    if (replacement) {
        if (files.size() >= 4096) return fail("Asset exceeds 4096 file limit");
        files.push_back(std::move(*replacement));
    }
    if (files.empty()) {
        return fail("Cannot remove the last file from an asset store item");
    }

    std::sort(files.begin(), files.end(),
              [](const PatchedFile& a, const PatchedFile& b) { return a.rel < b.rel; });

    std::ostringstream manifest;
    uint64_t total_bytes = 0;
    for (const auto& f : files) {
        manifest << f.sha256 << "  " << f.size << "  " << f.rel << '\n';
        total_bytes += f.size;
    }
    const std::string manifest_str = manifest.str();
    const std::string bundle_sha = sha256_bytes(manifest_str.data(), manifest_str.size());
    const std::string rev = bundle_sha.substr(0, 16);

    const fs::path item_root = store_root_fs / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
    const fs::path rev_dir = item_root / ("rev_" + rev);
    if (rev == cur->revision && fs::is_directory(rev_dir, ec)) {
        return *cur;
    }

    // 3. Stage into a temp sibling directory, then publish atomically.
    const fs::path tmp_rev = item_root / ("rev_" + rev + ".tmp_" + std::to_string(next_platform_bridge_seq()));
    fs::create_directories(tmp_rev, ec);
    if (ec) return fail("Failed to create temporary revision directory");

    for (const auto& f : files) {
        const fs::path dst = tmp_rev / core::path_from_utf8(f.rel);
        fs::create_directories(dst.parent_path(), ec);
        if (ec) {
            fs::remove_all(tmp_rev, ec);
            return fail("Failed to create subdirectories for patched asset");
        }
        fs::copy_file(f.src, dst, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            fs::remove_all(tmp_rev, ec);
            return fail("Failed to copy patched file: " + f.rel);
        }
    }
    {
        std::ofstream mfs(tmp_rev / ".ark_manifest.sha256", std::ios::binary | std::ios::trunc);
        mfs << manifest_str;
        if (!mfs) {
            mfs.close();
            fs::remove_all(tmp_rev, ec);
            return fail("Failed to write revision manifest");
        }
    }

    if (fs::exists(rev_dir, ec)) {
        // Identical target revision already existed (e.g. reverted to prior content): refresh in place.
        fs::remove_all(rev_dir, ec);
        ec.clear();
    }
    fs::rename(tmp_rev, rev_dir, ec);
    if (ec) {
        fs::remove_all(tmp_rev, ec);
        return fail("Failed to publish patched revision directory");
    }

    {
        const fs::path cur_tmp = item_root / "current.rev.tmp";
        const fs::path cur_dst = item_root / "current.rev";
        std::ofstream cfs(cur_tmp, std::ios::binary | std::ios::trunc);
        cfs << rev << '\n' << bundle_sha << '\n' << files.size() << '\n' << total_bytes << '\n';
        cfs.close();
        fs::rename(cur_tmp, cur_dst, ec);
        if (ec) {
            fs::copy_file(cur_tmp, cur_dst, fs::copy_options::overwrite_existing, ec);
            fs::remove(cur_tmp, ec);
        }
    }

    AssetStoreRecord rec;
    rec.ns = std::string(ns);
    rec.item_id = std::string(item_id);
    rec.revision = rev;
    rec.sha256 = bundle_sha;
    rec.root_dir = core::path_to_utf8(rev_dir);
    rec.file_count = static_cast<uint32_t>(files.size());
    rec.total_bytes = total_bytes;
    return rec;
}

std::optional<AssetStoreRecord> PlatformBridgeService::store_get(std::string_view ns,
                                                                 std::string_view item_id) const {
    if (!is_valid_store_token(ns) || !is_valid_store_token(item_id) || store_root_.empty()) {
        return std::nullopt;
    }
    const fs::path item_root = core::path_from_utf8(store_root_) / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
    std::ifstream ifs(item_root / "current.rev", std::ios::binary);
    if (!ifs.is_open()) return std::nullopt;

    AssetStoreRecord rec;
    rec.ns = std::string(ns);
    rec.item_id = std::string(item_id);
    std::getline(ifs, rec.revision);
    std::getline(ifs, rec.sha256);
    ifs >> rec.file_count >> rec.total_bytes;
    if (!rec.revision.empty() && rec.revision.back() == '\r') rec.revision.pop_back();
    if (!rec.sha256.empty() && rec.sha256.back() == '\r') rec.sha256.pop_back();
    const auto is_hex = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); };
    if (!ifs || rec.revision.size() != 16 || rec.sha256.size() != 64 || !rec.sha256.starts_with(rec.revision) ||
        !std::all_of(rec.sha256.begin(), rec.sha256.end(), is_hex) ||
        rec.file_count == 0 || rec.file_count > 4096) return std::nullopt;
    const fs::path rev_dir = item_root / ("rev_" + rec.revision);
    std::error_code ec;
    if (!fs::is_directory(rev_dir, ec)) return std::nullopt;
    rec.root_dir = core::path_to_utf8(rev_dir);
    return rec;
}

bool PlatformBridgeService::store_verify(std::string_view ns, std::string_view item_id,
                                         std::string* out_error) const {
    const auto fail = [&](std::string_view message) {
        if (out_error) *out_error = message;
        return false;
    };
    const auto record = store_get(ns, item_id);
    if (!record) return fail("Asset revision is unavailable");
    const fs::path root = core::path_from_utf8(record->root_dir);
    std::error_code ec;
    const auto canonical_root = fs::canonical(root, ec);
    const auto canonical_store = fs::canonical(core::path_from_utf8(store_root_), ec);
    if (ec || !path_is_inside_root(canonical_root, canonical_store)) return fail("Invalid asset revision root");
    const auto manifest_path = root / ".ark_manifest.sha256";
    const auto manifest_size = fs::file_size(manifest_path, ec);
    if (ec || manifest_size > 16 * 1024 * 1024) return fail("Invalid asset manifest size");
    std::ifstream in(manifest_path, std::ios::binary);
    std::string manifest(static_cast<size_t>(manifest_size), '\0');
    if (!in || !in.read(manifest.data(), static_cast<std::streamsize>(manifest.size())) ||
        sha256_bytes(manifest.data(), manifest.size()) != record->sha256) return fail("Asset manifest checksum failed");

    std::istringstream rows(manifest);
    std::string line;
    uint32_t count = 0;
    uint64_t total = 0;
    while (std::getline(rows, line)) {
        constexpr size_t kSizeStart = 66;
        const auto separator = line.find("  ", kSizeStart);
        if (line.size() < kSizeStart || line.compare(64, 2, "  ") != 0 || separator == std::string::npos) {
            return fail("Invalid asset manifest entry");
        }
        const std::string_view rel(line.data() + separator + 2, line.size() - separator - 2);
        if (!is_safe_relative_entry_path(rel) || is_blocked_executable_filename(rel)) return fail("Invalid asset name");
        const fs::path path = root / core::path_from_utf8(rel);
        if (!path_is_inside_root(path, canonical_root)) return fail("Asset escapes revision root");
        const auto size = fs::file_size(path, ec);
        if (ec || std::to_string(size) != std::string_view(line).substr(kSizeStart, separator - kSizeStart) ||
            size > UINT64_MAX - total) return fail("Asset size mismatch: " + std::string(rel));
        const auto sha = sha256_file(core::path_to_utf8(path));
        if (!sha || *sha != std::string_view(line).substr(0, 64)) return fail("Asset checksum failed: " + std::string(rel));
        ++count;
        total += size;
    }
    if (count != record->file_count || total != record->total_bytes) return fail("Asset manifest totals mismatch");
    return true;
}

std::vector<AssetStoreRecord> PlatformBridgeService::store_list(std::string_view ns) const {
    std::vector<AssetStoreRecord> out;
    if (!is_valid_store_token(ns) || store_root_.empty()) return out;
    std::error_code ec;
    const fs::path ns_dir = core::path_from_utf8(store_root_) / core::path_from_utf8(ns);
    if (!fs::is_directory(ns_dir, ec)) return out;
    for (const auto& ent : fs::directory_iterator(ns_dir, ec)) {
        if (ec || !ent.is_directory()) continue;
        const std::string item_id = core::path_to_utf8(ent.path().filename());
        if (auto rec = store_get(ns, item_id)) {
            out.push_back(std::move(*rec));
        }
    }
    std::sort(out.begin(), out.end(),
              [](const AssetStoreRecord& a, const AssetStoreRecord& b) { return a.item_id < b.item_id; });
    return out;
}

bool PlatformBridgeService::store_delete(std::string_view ns, std::string_view item_id, std::string* out_error) {
    if (!is_valid_store_token(ns) || !is_valid_store_token(item_id) || store_root_.empty()) {
        if (out_error) *out_error = "Invalid namespace or item_id";
        return false;
    }
    std::error_code ec;
    const fs::path store_root_fs = core::path_from_utf8(store_root_);
    const fs::path canon_store = fs::weakly_canonical(store_root_fs, ec);
    const fs::path item_root = store_root_fs / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
    if (!path_is_inside_root(item_root, canon_store)) {
        if (out_error) *out_error = "Store path escapes store_root";
        return false;
    }
    fs::remove_all(item_root, ec);
    if (ec) {
        if (out_error) *out_error = ec.message();
        return false;
    }
    return true;
}

uint32_t PlatformBridgeService::store_gc(std::string_view ns, std::string_view item_id) {
    const auto cur = store_get(ns, item_id);
    if (!cur) return 0;
    const std::string keep_name = "rev_" + cur->revision;
    const fs::path item_root = core::path_from_utf8(store_root_) / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
    std::error_code ec;
    uint32_t removed = 0;
    for (const auto& ent : fs::directory_iterator(item_root, ec)) {
        if (ec || !ent.is_directory()) continue;
        const std::string name = core::path_to_utf8(ent.path().filename());
        if (name.rfind("rev_", 0) == 0 && name != keep_name) {
            fs::remove_all(ent.path(), ec);
            if (!ec) ++removed;
        }
    }
    return removed;
}

template <class Requests, class Callback>
uint64_t PlatformBridgeService::begin_request_locked(Requests& requests, std::string& owner, Callback& callback) {
    if (!alive_->load(std::memory_order_acquire)) return 0;
    const auto id = next_platform_bridge_seq();
    if (!callback) return id;
    auto slot = active_dispatcher()->reserve_completion();
    if (!slot) return 0;
    requests.emplace(id, typename Requests::mapped_type{std::move(owner), std::move(callback), std::move(slot)});
    return id;
}

uint64_t PlatformBridgeService::show_alert(std::string owner_mod_id,
                                           const std::string& title,
                                           const std::string& message,
                                           const std::string& ok_label,
                                           DialogCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = begin_request_locked(pending_dialogs_, owner_mod_id, cb);
        if (!req_id) return 0;
        fn = jni_.show_alert;
    }
    if (fn) {
        fn(req_id, title, message, ok_label);
    } else {
        post_dialog_result(req_id, false, "JNI platform bridge not installed");
    }
    return req_id;
}

uint64_t PlatformBridgeService::show_confirm(std::string owner_mod_id,
                                             const std::string& title,
                                             const std::string& message,
                                             const std::string& ok_label,
                                             const std::string& cancel_label,
                                             DialogCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = begin_request_locked(pending_dialogs_, owner_mod_id, cb);
        if (!req_id) return 0;
        fn = jni_.show_confirm;
    }
    if (fn) {
        fn(req_id, title, message, ok_label, cancel_label);
    } else {
        post_dialog_result(req_id, false, "JNI platform bridge not installed");
    }
    return req_id;
}

uint64_t PlatformBridgeService::show_text_input(std::string owner_mod_id,
                                                const std::string& title,
                                                const std::string& hint,
                                                const std::string& initial_text,
                                                const std::string& ok_label,
                                                const std::string& cancel_label,
                                                DialogCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = begin_request_locked(pending_dialogs_, owner_mod_id, cb);
        if (!req_id) return 0;
        fn = jni_.show_text_input;
    }
    if (fn) {
        fn(req_id, title, hint, initial_text, ok_label, cancel_label);
    } else {
        post_dialog_result(req_id, false, "");
    }
    return req_id;
}

uint64_t PlatformBridgeService::show_form(std::string owner_mod_id,
                                          const std::string& title,
                                          const std::string& message,
                                          const std::vector<FormFieldSpec>& fields,
                                          const std::string& ok_label,
                                          const std::string& cancel_label,
                                          DialogCallback cb) {
    core::json::JsonArray arr;
    const size_t count = std::min<size_t>(fields.size(), 16u);
    arr.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        core::json::JsonObject obj;
        obj.emplace_back("key", core::json::JsonVal{fields[i].key});
        obj.emplace_back("label", core::json::JsonVal{fields[i].label});
        obj.emplace_back("hint", core::json::JsonVal{fields[i].hint});
        obj.emplace_back("initial", core::json::JsonVal{fields[i].initial_value});
        obj.emplace_back("password", core::json::JsonVal{fields[i].is_password});
        arr.emplace_back(core::json::JsonVal{std::move(obj)});
    }
    const std::string fields_json = core::json::serialize(core::json::JsonVal{std::move(arr)});

    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = begin_request_locked(pending_dialogs_, owner_mod_id, cb);
        if (!req_id) return 0;
        fn = jni_.show_form;
    }
    if (fn) {
        fn(req_id, title, message, fields_json, ok_label, cancel_label);
    } else {
        post_dialog_result(req_id, false, "");
    }
    return req_id;
}

uint64_t PlatformBridgeService::pick_directory(std::string owner_mod_id, PickerCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = begin_request_locked(pending_pickers_, owner_mod_id, cb);
        if (!req_id) return 0;
        fn = jni_.pick_directory;
    }
    if (fn) {
        fn(req_id);
    } else {
        post_picker_result(req_id, false, "", "Android SAF JNI bridge not installed (package ArkPlatformBridge DEX)");
    }
    return req_id;
}

uint64_t PlatformBridgeService::pick_file(std::string owner_mod_id,
                                          const std::string& mime_type,
                                          PickerCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = begin_request_locked(pending_pickers_, owner_mod_id, cb);
        if (!req_id) return 0;
        fn = jni_.pick_file;
    }
    if (fn) {
        fn(req_id, mime_type);
    } else {
        post_picker_result(req_id, false, "", "Android SAF JNI bridge not installed (package ArkPlatformBridge DEX)");
    }
    return req_id;
}

uint64_t PlatformBridgeService::export_file_to_directory(std::string owner_mod_id,
                                                         const std::string& src_path,
                                                         const std::string& suggested_name,
                                                         const std::string& mime_type,
                                                         PickerCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = begin_request_locked(pending_pickers_, owner_mod_id, cb);
        if (!req_id) return 0;
        fn = jni_.export_file_to_directory;
    }
    if (src_path.empty() || src_path.find('\0') != std::string::npos) {
        post_picker_result(req_id, false, "", "Source file path is empty or invalid");
        return req_id;
    }
    std::error_code ec;
    const fs::path src_fs = core::path_from_utf8(src_path);
    if (!fs::is_regular_file(src_fs, ec) || ec) {
        post_picker_result(req_id, false, "", "Source file to export does not exist");
        return req_id;
    }
    std::string clean_name = suggested_name;
    if (clean_name.empty()) {
        clean_name = core::path_to_utf8(src_fs.filename());
    }
    for (char& c : clean_name) {
        if (c == '/' || c == '\\' || c == ':' || c == '\r' || c == '\n' || c == '\t' || c == '\0') {
            c = '_';
        }
    }
    if (clean_name.empty() || clean_name == "." || clean_name == "..") {
        clean_name = "ark_export.dat";
    }
    const std::string effective_mime = mime_type.empty() ? std::string("application/octet-stream") : mime_type;
    if (fn) {
        fn(req_id, src_path, clean_name, effective_mime);
    } else {
        post_picker_result(req_id, false, "", "System directory export picker unavailable on this host");
    }
    return req_id;
}

template <class Requests>
void PlatformBridgeService::post_terminal(Requests& requests, CompletedEvent event) {
    const auto id = event.req_id;
    std::string owner;
    MainThreadDispatcher::CompletionSlot slot;
    {
        std::lock_guard lock(mutex_);
        auto it = requests.find(id);
        if (it == requests.end() || !it->second.completion) return;
        owner = it->second.owner_mod_id.empty() ? dispatcher_owner_ : it->second.owner_mod_id;
        slot = std::move(it->second.completion); // Ignore duplicate terminal events.
    }
    auto* dispatcher = active_dispatcher();
    if (!dispatcher || !dispatcher->post_completion(std::move(slot),
            [this, alive = alive_, event = std::move(event)] {
                if (alive->load(std::memory_order_acquire)) deliver_completed_event(event);
            }, owner)) {
        // Destroy any captured callback after releasing the service lock.
        typename Requests::node_type rejected;
        std::lock_guard lock(mutex_);
        rejected = requests.extract(id);
    }
}

void PlatformBridgeService::post_dialog_result(uint64_t req_id, bool accepted, std::string text) {
    CompletedEvent ev;
    ev.kind = CompletedEvent::Kind::Dialog;
    ev.req_id = req_id;
    ev.ok_or_accepted = accepted;
    ev.text_or_path = std::move(text);
    post_terminal(pending_dialogs_, std::move(ev));
}

void PlatformBridgeService::post_picker_result(uint64_t req_id, bool ok, std::string staged_path, std::string error) {
    CompletedEvent ev;
    ev.kind = CompletedEvent::Kind::Picker;
    ev.req_id = req_id;
    ev.ok_or_accepted = ok;
    ev.text_or_path = std::move(staged_path);
    ev.error = std::move(error);
    post_terminal(pending_pickers_, std::move(ev));
}

void PlatformBridgeService::post_image_result(uint64_t req_id, ImageProcessResult result) {
    CompletedEvent ev;
    ev.kind = CompletedEvent::Kind::Image;
    ev.req_id = req_id;
    ev.image_result = std::move(result);
    post_terminal(pending_images_, std::move(ev));
}

bool PlatformBridgeService::show_toast(const std::string& message, bool long_duration) {
    if (message.empty()) return false;
    std::function<void(const std::string&, bool)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.show_toast;
    }
    if (fn) {
        fn(message, long_duration);
        return true;
    }
    log(ARK_LOG_INFO, "Toast: " + message);
    return true;
}

uint64_t PlatformBridgeService::process_image(std::string owner_mod_id,
                                              const ImageProcessSpec& spec,
                                              ImageCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = begin_request_locked(pending_images_, owner_mod_id, cb);
        if (!req_id) return 0;
        fn = jni_.process_image;
    }
    if (fn) {
        core::json::JsonObject obj;
        obj.emplace_back("src_path", core::json::JsonVal{spec.src_path});
        obj.emplace_back("dst_path", core::json::JsonVal{spec.dst_path});
        obj.emplace_back("width", core::json::JsonVal{static_cast<double>(spec.width)});
        obj.emplace_back("height", core::json::JsonVal{static_cast<double>(spec.height)});
        obj.emplace_back("fit", core::json::JsonVal{spec.fit.empty() ? std::string("cover_crop") : spec.fit});
        obj.emplace_back("format", core::json::JsonVal{spec.format});
        obj.emplace_back("quality", core::json::JsonVal{static_cast<double>(std::clamp(spec.quality, 1, 100))});
        obj.emplace_back("bg_color", core::json::JsonVal{spec.bg_color});
        obj.emplace_back("max_input_pixels", core::json::JsonVal{static_cast<double>(spec.max_input_pixels)});
        fn(req_id, core::json::serialize(core::json::JsonVal{std::move(obj)}));
    } else {
        ImageProcessResult result;
        result.error = "UNSUPPORTED: image processing backend unavailable";
        post_image_result(req_id, std::move(result));
    }
    return req_id;
}

uint64_t PlatformBridgeService::render_placeholder_cover(std::string owner_mod_id,
                                                         const PlaceholderCoverSpec& spec,
                                                         ImageCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = begin_request_locked(pending_images_, owner_mod_id, cb);
        if (!req_id) return 0;
        fn = jni_.render_placeholder_cover;
    }
    if (fn) {
        core::json::JsonObject obj;
        obj.emplace_back("dst_path", core::json::JsonVal{spec.dst_path});
        obj.emplace_back("title", core::json::JsonVal{spec.title});
        obj.emplace_back("subtitle", core::json::JsonVal{spec.subtitle});
        obj.emplace_back("width", core::json::JsonVal{static_cast<double>(std::clamp(spec.width, 16, 4096))});
        obj.emplace_back("height", core::json::JsonVal{static_cast<double>(std::clamp(spec.height, 16, 4096))});
        obj.emplace_back("bg_top_color", core::json::JsonVal{spec.bg_top_color});
        obj.emplace_back("bg_bottom_color", core::json::JsonVal{spec.bg_bottom_color});
        obj.emplace_back("accent_color", core::json::JsonVal{spec.accent_color});
        obj.emplace_back("style", core::json::JsonVal{spec.style.empty() ? std::string("pack_card") : spec.style});
        fn(req_id, core::json::serialize(core::json::JsonVal{std::move(obj)}));
    } else {
        auto result = render_placeholder_cover_host(spec);
        post_image_result(req_id, std::move(result));
    }
    return req_id;
}

bool PlatformBridgeService::is_protected_system_key(int32_t android_key_code) noexcept {
    /* Hardware keys that MUST NEVER be intercepted or consumed by mods:
       24=VOLUME_UP, 25=VOLUME_DOWN, 26=POWER, 27=CAMERA, 79=HEADSETHOOK, 164=VOLUME_MUTE */
    return android_key_code == 24 || android_key_code == 25 || android_key_code == 26 ||
           android_key_code == 27 || android_key_code == 79 || android_key_code == 164;
}

bool PlatformBridgeService::set_window_input_block(bool block_touch, bool block_back_key, bool block_keyboard) {
    std::function<void(bool, bool, bool)> fn;
    {
        std::lock_guard lock(mutex_);
        window_block_touch_ = block_touch;
        window_block_back_ = block_back_key;
        window_block_keyboard_ = block_keyboard;
        fn = jni_.set_window_input_block;
    }
    if (fn) fn(block_touch, block_back_key, block_keyboard);
    return true;
}

void PlatformBridgeService::set_key_event_handler(KeyEventHandler handler) {
    std::function<void(bool)> fwd_fn;
    const bool enable = static_cast<bool>(handler);
    {
        std::lock_guard lock(mutex_);
        key_event_handler_ = std::move(handler);
        fwd_fn = jni_.set_key_forwarding_enabled;
    }
    if (fwd_fn) fwd_fn(enable);
}

bool PlatformBridgeService::dispatch_native_key_event(const PlatformKeyEvent& ev) {
    if (is_protected_system_key(ev.key_code)) return false;
    // Android calls from the window thread. Only the GL thread may enter Lua.
    using KeyTask = std::packaged_task<bool()>;
    std::shared_ptr<KeyTask> pending;
    KeyEventHandler handler;
    {
        auto target = acquire_callback_target();
        if (!target) return false;
        auto* dispatcher = target->active_dispatcher();
        if (!dispatcher || !dispatcher->has_main_thread()) return false;
        if (dispatcher->is_main_thread()) {
            std::lock_guard lock(target->mutex_);
            handler = target->key_event_handler_;
        } else {
            pending = std::make_shared<KeyTask>([ev, alive = target->alive_] {
                KeyEventHandler current;
                {
                    auto bound = acquire_callback_target();
                    if (!bound || bound->alive_ != alive) return false;
                    std::lock_guard lock(bound->mutex_);
                    current = bound->key_event_handler_;
                }
                return current && current(ev);
            });
            const auto id = dispatcher->post([weak = std::weak_ptr<KeyTask>(pending)] {
                if (auto task = weak.lock()) (*task)();
            }, target->dispatcher_owner_);
            if (!id) return false;
        }
    }
    if (!pending) return handler && handler(ev);

    // Never hold the service slot while waiting. An expired key must not run on a later frame.
    auto result = pending->get_future();
    if (result.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) return false;
    return result.get();
}

void PlatformBridgeService::deliver_completed_event(const CompletedEvent& ev) {
    if (ev.kind == CompletedEvent::Kind::Dialog) {
        DialogCallback cb;
        {
            std::lock_guard lock(mutex_);
            auto it = pending_dialogs_.find(ev.req_id);
            if (it != pending_dialogs_.end()) {
                cb = std::move(it->second.cb);
                pending_dialogs_.erase(it);
            }
        }
        if (cb) cb(ev.req_id, ev.ok_or_accepted, ev.text_or_path);
    } else if (ev.kind == CompletedEvent::Kind::Picker) {
        PickerCallback cb;
        {
            std::lock_guard lock(mutex_);
            auto it = pending_pickers_.find(ev.req_id);
            if (it != pending_pickers_.end()) {
                cb = std::move(it->second.cb);
                pending_pickers_.erase(it);
            }
        }
        if (cb) cb(ev.req_id, ev.ok_or_accepted, ev.text_or_path, ev.error);
    } else if (ev.kind == CompletedEvent::Kind::Image) {
        ImageCallback cb;
        {
            std::lock_guard lock(mutex_);
            auto it = pending_images_.find(ev.req_id);
            if (it != pending_images_.end()) {
                cb = std::move(it->second.cb);
                pending_images_.erase(it);
            }
        }
        if (cb) cb(ev.req_id, ev.image_result);
    } else if (ev.kind == CompletedEvent::Kind::UpdateProgress) {
        UpdateProgressCallback cb;
        {
            std::lock_guard lock(mutex_);
            if (auto it = pending_updates_.find(ev.req_id); it != pending_updates_.end()) {
                cb = it->second.on_progress;
            }
        }
        if (cb) cb(ev.req_id, ev.progress_percent, ev.text_or_path);
    } else if (ev.kind == CompletedEvent::Kind::UpdateResult) {
        UpdateResultCallback cb;
        {
            std::lock_guard lock(mutex_);
            auto it = pending_updates_.find(ev.req_id);
            if (it != pending_updates_.end()) {
                cb = std::move(it->second.on_complete);
                pending_updates_.erase(it);
            }
        }
        if (cb) cb(ev.req_id, ev.ok_or_accepted, ev.text_or_path, ev.error);
    }
}

void PlatformBridgeService::post_update_progress(uint64_t req_id, uint32_t percent, std::string stage) {
    std::string owner = dispatcher_owner_;
    {
        std::lock_guard lock(mutex_);
        const auto it = pending_updates_.find(req_id);
        if (it == pending_updates_.end() || !it->second.completion) return;
        if (!it->second.owner_mod_id.empty()) owner = it->second.owner_mod_id;
    }
    auto* d = active_dispatcher();
    if (!d) return;
    CompletedEvent ev;
    ev.kind = CompletedEvent::Kind::UpdateProgress;
    ev.req_id = req_id;
    ev.progress_percent = percent;
    ev.text_or_path = std::move(stage);
    auto alive = alive_;
    (void)d->post(
        [this, alive = std::move(alive), ev = std::move(ev)]() {
            if (!alive->load(std::memory_order_acquire)) return;
            deliver_completed_event(ev);
        },
        owner);
}

void PlatformBridgeService::post_update_result(uint64_t req_id, bool ok,
                                               std::string output_path, std::string message) {
    CompletedEvent ev;
    ev.kind = CompletedEvent::Kind::UpdateResult;
    ev.req_id = req_id;
    ev.ok_or_accepted = ok;
    ev.text_or_path = std::move(output_path);
    ev.error = std::move(message);
    post_terminal(pending_updates_, std::move(ev));
}

bool PlatformBridgeService::ed25519_verify_hex(std::string_view sig_hex,
                                               std::string_view msg,
                                               std::string_view pubkey_hex) noexcept {
    return core::crypto::ed25519_verify_hex(sig_hex, msg, pubkey_hex);
}

bool PlatformBridgeService::get_host_app_info(ArkHostAppInfo& out_info) const {
    std::memset(&out_info, 0, sizeof(out_info));
    out_info.struct_size = sizeof(out_info);
#if defined(_WIN32)
    out_info.pid = static_cast<int64_t>(_getpid());
#else
    out_info.pid = static_cast<int64_t>(getpid());
#endif
    copy_cstr("host", out_info.platform, sizeof(out_info.platform));
    copy_cstr("x64", out_info.arch, sizeof(out_info.arch));
    const std::string data_dir = !data_root_.empty() ? data_root_ : staging_root_;
    copy_cstr(data_dir, out_info.data_root, sizeof(out_info.data_root));
    if (!data_dir.empty()) {
        std::error_code ec;
        const auto sp = fs::space(core::path_from_utf8(data_dir), ec);
        if (!ec) out_info.available_storage_bytes = sp.available;
    }

    std::function<bool(ArkHostAppInfo&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.get_host_app_info;
    }
    if (fn) {
        (void)fn(out_info);
    }
    return true;
}

bool PlatformBridgeService::copy_text_to_clipboard(const std::string& text, std::string* out_error) {
    std::function<bool(const std::string&, std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.copy_text_to_clipboard;
    }
    if (!fn) {
        if (out_error) *out_error = "Clipboard bridge unavailable on this host";
        return false;
    }
    std::string err;
    const bool ok = fn(text, err);
    if (!ok && out_error) *out_error = err.empty() ? "Clipboard write failed" : err;
    return ok;
}

bool PlatformBridgeService::share_file(const std::string& file_path, const std::string& mime_type,
                                       const std::string& title, std::string* out_error) {
    std::function<bool(const std::string&, const std::string&, const std::string&, std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.share_file;
    }
    if (!fn) {
        if (out_error) *out_error = "File share bridge unavailable on this host";
        return false;
    }
    std::string err;
    const bool ok = fn(file_path, mime_type, title, err);
    if (!ok && out_error) *out_error = err.empty() ? "File share failed" : err;
    return ok;
}

bool PlatformBridgeService::open_url(const std::string& url, std::string* out_error) {
    std::function<bool(const std::string&, std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.open_url;
    }
    if (!fn) {
        if (out_error) *out_error = "URL handoff bridge unavailable on this host";
        return false;
    }
    std::string err;
    const bool ok = fn(url, err);
    if (!ok && out_error) *out_error = err.empty() ? "Failed opening URL" : err;
    return ok;
}

bool PlatformBridgeService::collect_platform_diagnostics(const std::string& session_dir,
                                                         int64_t prev_pid,
                                                         int64_t prev_start_ms,
                                                         int64_t cur_start_ms,
                                                         bool& out_prev_crash,
                                                         std::string* out_error) {
    out_prev_crash = false;
    std::function<bool(const std::string&, int64_t, int64_t, int64_t, bool&, std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.collect_platform_diagnostics;
    }
    if (fn) {
        std::string err;
        const bool ok = fn(session_dir, prev_pid, prev_start_ms, cur_start_ms, out_prev_crash, err);
        if (!ok && out_error) *out_error = err;
        return ok;
    }
    // Portable host fallback: mirror arkloader.log if present in <data_root>/logs/
    std::error_code ec;
    const fs::path session_fs = core::path_from_utf8(session_dir);
    fs::create_directories(session_fs, ec);
    if (!data_root_.empty()) {
        const fs::path log_src = core::path_from_utf8(data_root_) / "logs" / "arkloader.log";
        if (fs::is_regular_file(log_src, ec) && !ec) {
            fs::copy_file(log_src, session_fs / "arkloader.log",
                          fs::copy_options::overwrite_existing, ec);
        }
    }
    return true;
}

uint64_t PlatformBridgeService::repackage_and_install_update(std::string owner_mod_id,
                                                             const std::string& spec_json,
                                                             UpdateProgressCallback on_progress,
                                                             UpdateResultCallback on_complete) {
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        if (!alive_->load(std::memory_order_acquire)) return 0;
        req_id = next_platform_bridge_seq();
        auto slot = active_dispatcher()->reserve_completion();
        if (!slot) return 0;
        pending_updates_[req_id] = PendingUpdate{std::move(owner_mod_id),
                                                 std::move(on_progress),
                                                 std::move(on_complete), std::move(slot)};
        fn = jni_.repackage_and_install_update;
    }
    if (fn) {
        fn(req_id, spec_json);
        return req_id;
    }

    auto run = [this, req_id, spec_json] {
        if (!alive_->load(std::memory_order_acquire)) return;
        auto result = build_update_(spec_json, [this, req_id](uint32_t percent, const std::string& stage) {
            post_update_progress(req_id, percent, stage);
        });
        post_update_result(req_id, result.ok, std::move(result.path), std::move(result.message));
    };
    try {
        std::lock_guard lock(mutex_);
        if (!alive_->load(std::memory_order_acquire)) return 0;
        std::erase_if(update_workers_, [](auto& worker) {
            return worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        });
        update_workers_.reserve(update_workers_.size() + 1);
        update_workers_.push_back(std::async(std::launch::async, [this, req_id, run = std::move(run)] {
            try {
                run();
            } catch (const std::exception& ex) {
                post_update_result(req_id, false, "", ex.what());
            }
        }));
    } catch (const std::exception& ex) {
        post_update_result(req_id, false, "", ex.what());
    }
    return req_id;
}

void PlatformBridgeService::drain_on_main_thread() {
    if (auto* d = active_dispatcher()) {
        (void)d->drain(0);
    }
}

void PlatformBridgeService::set_visible_size_provider(VisibleSizeProvider provider) {
    std::lock_guard lock(mutex_);
    visible_size_provider_ = std::move(provider);
}

void PlatformBridgeService::set_safe_area_insets_override(std::optional<SafeAreaInsets> override_insets) {
    std::lock_guard lock(mutex_);
    safe_area_override_ = override_insets;
}

SafeAreaInsets PlatformBridgeService::get_safe_area_insets() const {
    std::function<bool(SafeAreaInsets&)> query_fn;
    VisibleSizeProvider vis_fn;
    {
        std::lock_guard lock(mutex_);
        if (safe_area_override_.has_value()) {
            return *safe_area_override_;
        }
        query_fn = jni_.get_safe_area_insets_normalized;
        vis_fn = visible_size_provider_;
    }
    if (!query_fn) return {};
    SafeAreaInsets norm{};
    if (!query_fn(norm)) return {};
    auto clamp_ratio = [](float v) -> float {
        if (!std::isfinite(v) || v < 0.0f) return 0.0f;
        return std::min(v, 0.45f);
    };
    float vis_w = 1280.0f;
    float vis_h = 720.0f;
    if (vis_fn) {
        const auto [w, h] = vis_fn();
        if (std::isfinite(w) && w > 1.0f && std::isfinite(h) && h > 1.0f) {
            vis_w = w;
            vis_h = h;
        }
    }
    return SafeAreaInsets{
        clamp_ratio(norm.top) * vis_h,
        clamp_ratio(norm.bottom) * vis_h,
        clamp_ratio(norm.left) * vis_w,
        clamp_ratio(norm.right) * vis_w,
    };
}

void PlatformBridgeService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    // User callbacks may re-enter the service when their last capture is released.
    decltype(pending_dialogs_) dialogs;
    decltype(pending_pickers_) pickers;
    decltype(pending_images_) images;
    decltype(pending_updates_) updates;
    decltype(store_watches_) watches;
    auto detach = [mod_id](auto& requests, auto& retired) {
        for (auto it = requests.begin(); it != requests.end();) {
            if (it->second.owner_mod_id == mod_id) retired.insert(requests.extract(it++));
            else ++it;
        }
    };
    std::lock_guard lock(mutex_);
    detach(pending_dialogs_, dialogs);
    detach(pending_pickers_, pickers);
    detach(pending_images_, images);
    detach(pending_updates_, updates);
    detach(store_watches_, watches);
    store_watch_count_.store(static_cast<uint32_t>(store_watches_.size()), std::memory_order_release);
}

PlatformBridgeStatus PlatformBridgeService::status() const {
    std::lock_guard lock(mutex_);
    PlatformBridgeStatus st;
    st.jni_bridge_available = jni_available_;
    st.zlib_deflate_available = SecureZipExtractor::has_zlib_deflate();
    st.pending_requests = static_cast<uint32_t>(
        pending_dialogs_.size() + pending_pickers_.size() + pending_images_.size() + pending_updates_.size());
    st.store_root = store_root_;
    st.staging_root = staging_root_;
    return st;
}

bool PlatformBridgeService::is_confined_import_path(std::string_view active_mod_id,
                                                    std::string_view raw_path,
                                                    std::string_view mod_files_root,
                                                    bool allow_store,
                                                    bool require_strict_subdir) const {
    if (active_mod_id.empty() || active_mod_id == "ark.mod_manager") return true;
    const auto st = status();
    if (st.staging_root.empty() && st.store_root.empty()) return true;
    if (raw_path.empty() || raw_path.find('\0') != std::string_view::npos) return false;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path target = fs::weakly_canonical(core::path_from_utf8(raw_path), ec);
    if (ec || target.empty()) return false;
    auto under = [&](const fs::path& base) {
        ec.clear();
        const fs::path canon = fs::weakly_canonical(base, ec);
        return !ec && !canon.empty() &&
               std::mismatch(canon.begin(), canon.end(), target.begin(), target.end()).first == canon.end() &&
               (!require_strict_subdir || target != canon);
    };
    if (!st.staging_root.empty() && under(core::path_from_utf8(st.staging_root))) return true;
    if (allow_store && !st.store_root.empty() && is_valid_store_token(active_mod_id) &&
        under(core::path_from_utf8(st.store_root) / core::path_from_utf8(active_mod_id))) {
        return true;
    }
    if (!mod_files_root.empty() && under(core::path_from_utf8(mod_files_root))) return true;
    return false;
}

} // namespace ark::runtime
