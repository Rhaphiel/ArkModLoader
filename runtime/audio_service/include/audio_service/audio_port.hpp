#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace ark::core {
class NativeHookRegistry;
}

namespace ark::runtime {

struct AudioRateStatus {
    float requested_rate = 1.0f;
    float applied_rate = 1.0f;
    int32_t pitch_dsp_stages = 0;
    bool pitch_preserve = false;
    bool fallback_active = false;
    std::string diagnostic_code;
    float source_rate = 1.0f;
    bool source_override = false;
};

/**
 * Narrow Pure-Virtual Service Port for Audio BGM/SFX & Playback Rate Control (`audio`).
 */
class IAudioPort {
public:
    static constexpr std::string_view kPortName = "IAudioPort";

    using SfxPathResolverFn = std::function<std::optional<std::string>(std::string_view raw_path)>;

    virtual ~IAudioPort() = default;

    [[nodiscard]] virtual bool ready() const noexcept = 0;
    [[nodiscard]] virtual bool provider_ready() const noexcept = 0;

    virtual void forget_song() = 0;
    virtual void set_pitch_preserve(bool enabled) noexcept = 0;
    [[nodiscard]] virtual bool is_pitch_preserve() const noexcept { return false; }
    virtual void set_desired_song_rate(float rate) = 0;
    [[nodiscard]] virtual float effective_song_rate() const noexcept { return 1.0f; }
    [[nodiscard]] virtual AudioRateStatus rate_status() const { return {}; }

    virtual bool load_bgm(std::string_view path, int channel = 0) = 0;
    virtual bool play_bgm(bool loop = true, int start_ms = 0, int channel = 0) = 0;
    virtual bool unload_bgm(int channel = 0) = 0;
    virtual bool set_bgm_paused(bool paused, int channel = 0) = 0;
    virtual bool set_bgm_volume(float volume, int channel = 0) = 0;
    [[nodiscard]] virtual int32_t get_bgm_position(int channel = 0) = 0;
    virtual bool set_bgm_position(int32_t pos_ms, int channel = 0) = 0;
    virtual bool seek_gameplay_bgm(int32_t pos_ms) = 0;
    virtual void clear_gameplay_hit_sfx_history() {}

    /* Exclusive mod BGM takeover & native BGM suppression (prevents native menu/songselect/sandbox BGM leaks) */
    virtual bool acquire_bgm_control(std::string_view /*owner_mod_id*/) { return false; }
    virtual bool release_bgm_control(std::string_view /*owner_mod_id*/) { return false; }
    virtual void release_all_bgm_control() {}
    virtual void set_native_bgm_suppressed(bool /*suppressed*/) {}
    virtual bool stop_all_bgm() { return false; }

    virtual bool play_sfx_file(std::string_view path, bool loop = false, float volume = 1.0f) = 0;
    virtual bool stop_sfx_file(std::string_view path) = 0;
    virtual bool preload_sfx_file(std::string_view path) = 0;

    virtual uint64_t add_sfx_path_resolver(std::string_view owner_mod_id,
                                           SfxPathResolverFn resolver,
                                           int32_t priority = 0) = 0;
    virtual bool remove_sfx_path_resolver(uint64_t resolver_id) = 0;
    virtual size_t unregister_mod(std::string_view owner_mod_id) = 0;

    virtual bool install_essential_vfs_redirect_hooks(core::NativeHookRegistry&) { return false; }
};

} // namespace ark::runtime
