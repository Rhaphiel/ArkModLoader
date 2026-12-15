#include "audio_service/fmod_audio_service.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>

#include "ark/core/binding_profile.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark/core/vfs.hpp"
#include "game/platform_bindings.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {

template <typename Fn>
Fn lookup_fn(const FmodAudioService::SymbolLookupFn& lookup, const char* name) {
    return reinterpret_cast<Fn>(lookup ? lookup(name) : nullptr);
}

using LoadBgmHookFn = void (*)(void* self, const char* path, int slot);
using PlayBgmHookFn = void (*)(void* self, bool loop, int start_ms, int slot);
using UnloadBgmHookFn = void (*)(void* self, int slot);
using PreloadSfxInternalHookFn = void* (*)(void* self, const char* path);
using ScheduleSfxFn = void (*)(void* self, const void* events);

bool& in_sfx_resolver_flag() noexcept {
    static thread_local bool flag = false;
    return flag;
}

bool& in_sdk_bgm_call_flag() noexcept {
    static thread_local bool flag = false;
    return flag;
}

struct SdkBgmCallGuard {
    bool prev;
    SdkBgmCallGuard() noexcept : prev(in_sdk_bgm_call_flag()) { in_sdk_bgm_call_flag() = true; }
    ~SdkBgmCallGuard() noexcept { in_sdk_bgm_call_flag() = prev; }
};

constexpr int kDspTypePitchShift = 13; // FMOD_DSP_TYPE_PITCHSHIFT
constexpr int kPitchShiftPitch = 0;    // FMOD_DSP_PITCHSHIFT_PITCH
constexpr int kPitchShiftFftParam = 1; // FMOD_DSP_PITCHSHIFT_FFTSIZE
constexpr float kPitchShiftFftSize = 2048.0f;
constexpr uint32_t kFmodModeOpenOnly = 0x00000800u;
constexpr uint32_t kFmodModeCreateStream = 0x00000080u;
constexpr size_t kWaveformLruCapacity = 32u;

// SDK clocks use source milliseconds. Only the active replacement file uses media milliseconds.
int32_t scale_ms(int32_t ms, double ratio) noexcept {
    if (ms <= 0 || ratio == 1.0) return ms;
    return static_cast<int32_t>(std::llround(std::min(ms * ratio, static_cast<double>(INT32_MAX))));
}

uint16_t read_u16_le(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t read_u32_le(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

bool decode_wav_waveform(const WaveformRequest& req, WaveformResult& out) {
    std::ifstream in(core::path_from_utf8(req.resolved_path), std::ios::binary);
    if (!in) {
        out.error = "Unable to open audio file: " + req.resolved_path;
        return false;
    }
    uint8_t riff[12]{};
    if (!in.read(reinterpret_cast<char*>(riff), 12)) {
        out.error = "Audio file too small";
        return false;
    }
    if (std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        return false; /* Not a WAV container; let caller fall back to FMOD decoder */
    }

    uint16_t audio_format = 0;
    uint16_t channels = 0;
    uint32_t sample_rate = 0;
    uint16_t bits_per_sample = 0;
    std::streampos data_pos = 0;
    uint32_t data_size = 0;
    bool have_fmt = false;
    bool have_data = false;

    while (in && (!have_fmt || !have_data)) {
        uint8_t hdr[8]{};
        if (!in.read(reinterpret_cast<char*>(hdr), 8)) break;
        const uint32_t chunk_sz = read_u32_le(hdr + 4);
        if (std::memcmp(hdr, "fmt ", 4) == 0 && chunk_sz >= 16) {
            std::vector<uint8_t> fmt(std::min<uint32_t>(chunk_sz, 64u));
            if (!in.read(reinterpret_cast<char*>(fmt.data()), static_cast<std::streamsize>(fmt.size()))) break;
            if (chunk_sz > fmt.size()) {
                in.seekg(static_cast<std::streamoff>(chunk_sz - fmt.size()), std::ios::cur);
            }
            audio_format = read_u16_le(fmt.data() + 0);
            channels = read_u16_le(fmt.data() + 2);
            sample_rate = read_u32_le(fmt.data() + 4);
            bits_per_sample = read_u16_le(fmt.data() + 14);
            have_fmt = true;
        } else if (std::memcmp(hdr, "data", 4) == 0) {
            data_pos = in.tellg();
            data_size = chunk_sz;
            have_data = true;
            break;
        } else {
            in.seekg(static_cast<std::streamoff>(chunk_sz), std::ios::cur);
        }
        if ((chunk_sz & 1u) != 0u) {
            in.seekg(1, std::ios::cur);
        }
    }

    if (!have_fmt || !have_data || channels == 0 || sample_rate == 0 || bits_per_sample == 0) {
        out.error = "Invalid or incomplete WAV header";
        return false;
    }
    const bool is_pcm = (audio_format == 1u);
    const bool is_float = (audio_format == 3u && bits_per_sample == 32u);
    if (!is_pcm && !is_float) {
        out.error = "Unsupported WAV format code";
        return false;
    }
    const uint32_t bytes_per_sample = bits_per_sample / 8u;
    if (bytes_per_sample == 0 || (is_pcm && bytes_per_sample > 4u)) {
        out.error = "Unsupported WAV bit depth";
        return false;
    }
    const uint32_t frame_bytes = bytes_per_sample * channels;
    const uint64_t total_frames = data_size / frame_bytes;
    if (total_frames == 0) {
        out.error = "WAV audio stream is empty";
        return false;
    }

    const int32_t duration_ms = static_cast<int32_t>(
        std::min<uint64_t>((total_frames * 1000ull) / sample_rate, static_cast<uint64_t>(INT32_MAX)));
    const int32_t start_ms = std::clamp(req.start_ms, 0, duration_ms);
    const int32_t end_ms = (req.end_ms >= 0) ? std::clamp(req.end_ms, start_ms, duration_ms) : duration_ms;
    const uint64_t start_frame = std::min<uint64_t>((static_cast<uint64_t>(start_ms) * sample_rate) / 1000ull, total_frames);
    uint64_t end_frame = std::min<uint64_t>((static_cast<uint64_t>(end_ms) * sample_rate) / 1000ull, total_frames);
    if (end_frame <= start_frame) end_frame = total_frames;
    const uint64_t range_frames = std::max<uint64_t>(1ull, end_frame - start_frame);

    const int32_t bin_count = std::clamp(req.bins, 16, 4096);
    std::vector<double> accum(static_cast<size_t>(bin_count), 0.0);
    std::vector<uint64_t> counts(static_cast<size_t>(bin_count), 0ull);

    in.clear();
    in.seekg(data_pos + static_cast<std::streamoff>(start_frame * frame_bytes));

    constexpr size_t kChunkFrames = 4096u;
    std::vector<uint8_t> buf(kChunkFrames * frame_bytes);
    uint64_t frames_read = 0;
    while (frames_read < range_frames && in) {
        const uint64_t want_frames = std::min<uint64_t>(kChunkFrames, range_frames - frames_read);
        const size_t want_bytes = static_cast<size_t>(want_frames * frame_bytes);
        in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(want_bytes));
        const size_t got_bytes = static_cast<size_t>(in.gcount());
        const uint64_t got_frames = got_bytes / frame_bytes;
        if (got_frames == 0) break;

        for (uint64_t f = 0; f < got_frames; ++f) {
            const uint8_t* fp = buf.data() + static_cast<size_t>(f * frame_bytes);
            double frame_amp = 0.0;
            for (uint16_t ch = 0; ch < channels; ++ch) {
                const uint8_t* sp = fp + static_cast<size_t>(ch * bytes_per_sample);
                double s = 0.0;
                if (is_float) {
                    float fv = 0.0f;
                    std::memcpy(&fv, sp, sizeof(float));
                    s = std::isfinite(fv) ? std::clamp(static_cast<double>(fv), -1.0, 1.0) : 0.0;
                } else if (bytes_per_sample == 1u) {
                    s = (static_cast<double>(sp[0]) - 128.0) / 128.0;
                } else if (bytes_per_sample == 2u) {
                    const int16_t v = static_cast<int16_t>(read_u16_le(sp));
                    s = static_cast<double>(v) / 32768.0;
                } else if (bytes_per_sample == 3u) {
                    int32_t v = static_cast<int32_t>(sp[0]) |
                                (static_cast<int32_t>(sp[1]) << 8) |
                                (static_cast<int32_t>(sp[2]) << 16);
                    if (v & 0x800000) v |= ~0xFFFFFF;
                    s = static_cast<double>(v) / 8388608.0;
                } else {
                    const int32_t v = static_cast<int32_t>(read_u32_le(sp));
                    s = static_cast<double>(v) / 2147483648.0;
                }
                const double a = std::fabs(s);
                if (req.rms_mode) frame_amp += a * a;
                else if (a > frame_amp) frame_amp = a;
            }
            if (req.rms_mode) frame_amp /= static_cast<double>(channels);
            const size_t bidx = std::min<size_t>(
                static_cast<size_t>(((frames_read + f) * static_cast<uint64_t>(bin_count)) / range_frames),
                static_cast<size_t>(bin_count - 1));
            if (req.rms_mode) {
                accum[bidx] += frame_amp;
                counts[bidx] += 1u;
            } else {
                if (frame_amp > accum[bidx]) accum[bidx] = frame_amp;
            }
        }
        frames_read += got_frames;
    }

    out.bins.resize(static_cast<size_t>(bin_count), 0.0f);
    double max_val = 0.0;
    for (int32_t i = 0; i < bin_count; ++i) {
        const size_t idx = static_cast<size_t>(i);
        const double v = req.rms_mode
            ? (counts[idx] > 0 ? std::sqrt(accum[idx] / static_cast<double>(counts[idx])) : 0.0)
            : accum[idx];
        out.bins[idx] = static_cast<float>(std::clamp(v, 0.0, 1.0));
        if (v > max_val) max_val = v;
    }
    if (max_val > 1e-6 && max_val < 0.999) {
        const float inv = static_cast<float>(1.0 / max_val);
        for (float& b : out.bins) b = std::clamp(b * inv, 0.0f, 1.0f);
    }
    out.ok = true;
    out.duration_ms = duration_ms;
    out.sample_rate = static_cast<int32_t>(sample_rate);
    out.channels = static_cast<int32_t>(channels);
    return true;
}

bool parse_song_id_and_diff_from_path(std::string_view raw_path,
                                      std::string& out_song_id,
                                      int32_t& out_diff) {
    out_song_id.clear();
    out_diff = -1;
    if (raw_path.empty()) return false;
    std::string norm(raw_path);
    std::replace(norm.begin(), norm.end(), '\\', '/');
    size_t pos = norm.find("/songs/");
    if (pos != std::string::npos) {
        pos += 7;
    } else if (norm.starts_with("songs/")) {
        pos = 6;
    } else {
        return false;
    }
    const size_t slash = norm.find('/', pos);
    if (slash == std::string::npos || slash <= pos) return false;
    out_song_id = norm.substr(pos, slash - pos);
    const std::string_view file = std::string_view(norm).substr(slash + 1);
    if (file.size() >= 2 && file[0] >= '0' && file[0] <= '4' && file[1] == '.') {
        out_diff = static_cast<int32_t>(file[0] - '0');
    }
    return !out_song_id.empty();
}

} // namespace

struct FmodAudioService::DetourSlots {
    struct ScheduleSfxTag {
        using Service = FmodAudioService;
        static void invoke(FmodAudioService* svc, ScheduleSfxFn next, void* provider, const void* events) {
            if (!next) return;
            if (!svc || svc->sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
                next(provider, events);
                return;
            }
            const auto* dispatcher = svc->dispatcher_.load(std::memory_order_acquire);
            const auto source = bindings::scheduled_sfx_events(events);
            if ((dispatcher && !dispatcher->is_main_thread()) || source.empty()) {
                next(provider, events);
                return;
            }
            const bindings::AudioProviderView view(provider, svc->bindings_.get());
            const auto first_voice = view.scheduled_voice_count();
            std::vector<int32_t> times;
            times.reserve(source.size());
            for (const auto& event : source) times.push_back(event.time_ms);
            next(provider, events);
            svc->record_scheduled_sfx(provider, first_voice, times);
        }
    };
    struct LoadBgmTag {
        using Service = FmodAudioService;
        static void invoke(FmodAudioService* svc, LoadBgmHookFn fn, void* self, const char* path, int slot) {
            if (svc && self) {
                svc->live_provider_.store(self, std::memory_order_release);
            }
            if (svc && !in_sdk_bgm_call_flag() && svc->is_native_bgm_blocked()) {
                return;
            }
            std::string overridden;
            const char* effective = path;
            float rendered_rate = 0.0f;
            if (svc && slot == 0) {
                if (path && svc->gameplay_bgm_layout_verified_ &&
                    svc->sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
                    float matched_rate = 0.0f;
                    overridden = svc->resolve_bgm_override_for_path(path, &matched_rate);
                    std::error_code ec;
                    if (!overridden.empty() && std::filesystem::is_regular_file(overridden, ec)) {
                        effective = overridden.c_str();
                        rendered_rate = matched_rate;
                    }
                }
            }
            if (svc && path && effective == path) {
                overridden = svc->resolve_vfs_audio_path(path);
                if (!overridden.empty()) effective = overridden.c_str();
            }
            if (fn) fn(self, effective, slot);
            if (svc && slot == 0) svc->bgm_override_rate_.store(rendered_rate, std::memory_order_release);
            if (svc) svc->on_load_bgm_post(self, path, slot);
        }
    };
    struct PlayBgmTag {
        using Service = FmodAudioService;
        static void invoke(FmodAudioService* svc, PlayBgmHookFn fn, void* self, bool loop, int start_ms, int slot) {
            if (svc && self) {
                svc->live_provider_.store(self, std::memory_order_release);
            }
            if (svc && !in_sdk_bgm_call_flag() && svc->is_native_bgm_blocked()) {
                return;
            }
            if (fn) fn(self, loop, start_ms, slot);
            if (svc) svc->on_play_bgm_post(self, loop, start_ms, slot);
        }
    };
    struct UnloadBgmTag {
        using Service = FmodAudioService;
        static void invoke(FmodAudioService* svc, UnloadBgmHookFn fn, void* self, int slot) {
            if (svc && !in_sdk_bgm_call_flag() && svc->is_native_bgm_blocked()) {
                return;
            }
            if (svc && slot == 0) {
                svc->bgm_override_rate_.store(0.0f, std::memory_order_release);
                if (svc->schedule_sfx_hook_) svc->clear_scheduled_sfx();
            }
            if (svc && svc->gameplay_bgm_layout_verified_ && self && slot >= 0) {
                const bindings::AudioProviderView view(self, svc->bindings_.get());
                const size_t slot_count = view.bgm_slot_count();
                if (slot_count > 0 &&
                    (static_cast<size_t>(slot) >= slot_count ||
                     view.bgm_sound_at(static_cast<size_t>(slot)) == nullptr)) {
                    // Guard against AudioManager/AudioProvider desync: calling FMOD Sound::release(nullptr)
                    // throws an uncaught std::runtime_error inside AudioProviderFMOD::checkFMODError.
                    if (slot == 0) {
                        svc->song_audio_active_.store(false, std::memory_order_release);
                        svc->forget_song();
                    }
                    return;
                }
            }
            if (fn) {
                try {
                    fn(self, slot);
                } catch (const std::exception& e) {
                    if (svc && svc->logger_) {
                        svc->logger_->log(ARK_LOG_WARN, "FmodAudio",
                                          "Suppressed native unloadBGM(slot=" + std::to_string(slot) +
                                              ") exception: " + std::string(e.what()));
                    }
                } catch (...) {
                    if (svc && svc->logger_) {
                        svc->logger_->log(ARK_LOG_WARN, "FmodAudio",
                                          "Suppressed unknown native unloadBGM(slot=" + std::to_string(slot) +
                                              ") exception");
                    }
                }
            }
            if (svc && slot == 0) {
                svc->song_audio_active_.store(false, std::memory_order_release);
                svc->forget_song();
            }
        }
    };
    struct PreloadSfxTag {
        using Service = FmodAudioService;
        static void* invoke(FmodAudioService* svc, PreloadSfxInternalHookFn fn, void* self, const char* path) {
            if (!fn) return nullptr;
            if (!in_sfx_resolver_flag() && path && path[0] != '\0' && svc) {
                struct Guard {
                    bool prev;
                    Guard() noexcept : prev(in_sfx_resolver_flag()) { in_sfx_resolver_flag() = true; }
                    ~Guard() noexcept { in_sfx_resolver_flag() = prev; }
                } guard;
                const std::string resolved = svc->resolve_sfx_path(path);
                if (!resolved.empty() && resolved != path) {
                    return fn(self, resolved.c_str());
                }
            }
            return fn(self, path);
        }
    };

    using LoadBgmPool = core::TrampolineSlotPool<LoadBgmTag, void(void*, const char*, int), 8>;
    using PlayBgmPool = core::TrampolineSlotPool<PlayBgmTag, void(void*, bool, int, int), 8>;
    using UnloadBgmPool = core::TrampolineSlotPool<UnloadBgmTag, void(void*, int), 8>;
    using PreloadSfxPool = core::TrampolineSlotPool<PreloadSfxTag, void*(void*, const char*), 8>;
    using ScheduleSfxPool = core::TrampolineSlotPool<ScheduleSfxTag, void(void*, const void*), 8>;

    LoadBgmPool::Lease load_bgm_lease;
    PlayBgmPool::Lease play_bgm_lease;
    UnloadBgmPool::Lease unload_bgm_lease;
    PreloadSfxPool::Lease preload_sfx_lease;
    ScheduleSfxPool::Lease schedule_sfx_lease;
};

FmodAudioService::FmodAudioService(core::ILogger* logger, MainThreadDispatcher* main_thread,
                                   const core::VirtualFileSystem* vfs)
    : logger_(logger),
      vfs_(vfs),
      alive_(std::make_shared<std::atomic<bool>>(true)),
      slots_(std::make_unique<DetourSlots>()) {
    dispatcher_owner_ = "fmod_audio:" + std::to_string(reinterpret_cast<uintptr_t>(this));
    if (main_thread) {
        dispatcher_.store(main_thread, std::memory_order_release);
    } else {
        owned_dispatcher_ = std::make_unique<MainThreadDispatcher>();
        dispatcher_.store(owned_dispatcher_.get(), std::memory_order_release);
    }
}

FmodAudioService::~FmodAudioService() {
    if (alive_) alive_->store(false, std::memory_order_release);
    {
        std::lock_guard lock(waveform_mutex_);
        waveform_stop_ = true;
        waveform_queue_.clear();
        pending_waveforms_.clear();
    }
    waveform_cv_.notify_all();
    if (waveform_worker_.joinable()) {
        waveform_worker_.join();
    }
    if (auto* disp = dispatcher_.load(std::memory_order_acquire)) {
        disp->cancel_for_owner(dispatcher_owner_);
    }
    uninstall_provider_hooks();
}

void FmodAudioService::bind_main_thread(MainThreadDispatcher* main_thread) {
    if (main_thread) {
        dispatcher_.store(main_thread, std::memory_order_release);
    }
}

MainThreadDispatcher* FmodAudioService::active_dispatcher() noexcept {
    if (auto* d = dispatcher_.load(std::memory_order_acquire)) return d;
    if (!owned_dispatcher_) owned_dispatcher_ = std::make_unique<MainThreadDispatcher>();
    dispatcher_.store(owned_dispatcher_.get(), std::memory_order_release);
    return owned_dispatcher_.get();
}

void FmodAudioService::drain_on_main_thread() {
    if (auto* d = active_dispatcher()) {
        (void)d->drain();
    }
}

bool FmodAudioService::resolve_from_loader(const SymbolLookupFn& lookup) {
    FmodApiTable t{};
    t.channel_set_frequency     = lookup_fn<decltype(t.channel_set_frequency)>(lookup, "FMOD_Channel_SetFrequency");
    t.channel_get_frequency     = lookup_fn<decltype(t.channel_get_frequency)>(lookup, "FMOD_Channel_GetFrequency");
    t.channel_set_position      = lookup_fn<decltype(t.channel_set_position)>(lookup, "FMOD_Channel_SetPosition");
    t.channel_get_position      = lookup_fn<decltype(t.channel_get_position)>(lookup, "FMOD_Channel_GetPosition");
    t.channel_set_paused        = lookup_fn<decltype(t.channel_set_paused)>(lookup, "FMOD_Channel_SetPaused");
    t.channel_get_paused        = lookup_fn<decltype(t.channel_get_paused)>(lookup, "FMOD_Channel_GetPaused");
    t.channel_is_playing        = lookup_fn<decltype(t.channel_is_playing)>(lookup, "FMOD_Channel_IsPlaying");
    t.channel_get_current_sound = lookup_fn<decltype(t.channel_get_current_sound)>(lookup, "FMOD_Channel_GetCurrentSound");
    t.sound_get_length          = lookup_fn<decltype(t.sound_get_length)>(lookup, "FMOD_Sound_GetLength");
    t.sound_get_name            = lookup_fn<decltype(t.sound_get_name)>(lookup, "FMOD_Sound_GetName");
    t.sound_get_defaults        = lookup_fn<decltype(t.sound_get_defaults)>(lookup, "FMOD_Sound_GetDefaults");
    t.group_get_num_channels    = lookup_fn<decltype(t.group_get_num_channels)>(lookup, "FMOD_ChannelGroup_GetNumChannels");
    t.group_get_channel         = lookup_fn<decltype(t.group_get_channel)>(lookup, "FMOD_ChannelGroup_GetChannel");
    t.channel_get_system_object = lookup_fn<decltype(t.channel_get_system_object)>(lookup, "FMOD_Channel_GetSystemObject");
    t.system_create_dsp_by_type = lookup_fn<decltype(t.system_create_dsp_by_type)>(lookup, "FMOD_System_CreateDSPByType");
    t.dsp_set_parameter_float   = lookup_fn<decltype(t.dsp_set_parameter_float)>(lookup, "FMOD_DSP_SetParameterFloat");
    t.channel_add_dsp           = lookup_fn<decltype(t.channel_add_dsp)>(lookup, "FMOD_Channel_AddDSP");
    t.channel_remove_dsp        = lookup_fn<decltype(t.channel_remove_dsp)>(lookup, "FMOD_Channel_RemoveDSP");
    t.dsp_release               = lookup_fn<decltype(t.dsp_release)>(lookup, "FMOD_DSP_Release");
    t.system_create_sound       = lookup_fn<decltype(t.system_create_sound)>(lookup, "FMOD_System_CreateSound");
    t.sound_get_format          = lookup_fn<decltype(t.sound_get_format)>(lookup, "FMOD_Sound_GetFormat");
    t.sound_read_data           = lookup_fn<decltype(t.sound_read_data)>(lookup, "FMOD_Sound_ReadData");
    t.sound_release             = lookup_fn<decltype(t.sound_release)>(lookup, "FMOD_Sound_Release");
    t.system_get_software_format = lookup_fn<decltype(t.system_get_software_format)>(lookup, "FMOD_System_GetSoftwareFormat");
    t.channel_get_dsp_clock = lookup_fn<decltype(t.channel_get_dsp_clock)>(lookup, "FMOD_Channel_GetDSPClock");
    t.channel_get_delay = lookup_fn<decltype(t.channel_get_delay)>(lookup, "FMOD_Channel_GetDelay");
    t.channel_set_delay = lookup_fn<decltype(t.channel_set_delay)>(lookup, "FMOD_Channel_SetDelay");
    t.channel_stop = lookup_fn<decltype(t.channel_stop)>(lookup, "FMOD_Channel_Stop");

    api_ = t;
    if (logger_) {
        logger_->log(api_.basic_ready() ? ARK_LOG_INFO : ARK_LOG_WARN, "FmodAudio",
                     api_.basic_ready()
                         ? "Resolved FMOD C API symbols (ChannelGroup unwrap + pitch DSP supported)"
                         : "Incomplete FMOD C API exports; audio rate/seek disabled");
    }
    return api_.basic_ready();
}

void FmodAudioService::bind_api_table(const FmodApiTable& table) {
    api_ = table;
    forget_song();
}

void FmodAudioService::bind_provider_table(const AudioProviderApiTable& table, bool gameplay_bgm_layout_verified) {
    provider_api_ = table;
    gameplay_bgm_layout_verified_ = gameplay_bgm_layout_verified;
}

// Some builds link FMOD into the game and export neither its C API nor
// the audio provider. Use only functions verified against this image.
bool FmodAudioService::bind_static_bgm(const core::IBinaryImage& image) {
    core::SignatureResolver resolver(image);
    auto bind = [&]<typename Fn>(Fn& fn, std::string_view name) {
        const auto address = resolver.verify_entry(core::VerifiedEntry{name});
        if (address) fn = reinterpret_cast<Fn>(*address);
    };
    FmodApiTable api{};
    bind(api.channel_set_frequency, "FMOD::Channel::setFrequency");
    bind(api.channel_get_frequency, "FMOD::Channel::getFrequency");
    bind(api.channel_set_position, "FMOD::Channel::setPosition");
    bind(api.channel_get_position, "FMOD::Channel::getPosition");
    bind(api.channel_control_set_paused, "FMOD::ChannelControl::setPaused");
    bind(api.channel_control_get_paused, "FMOD::ChannelControl::getPaused");
    bind(api.channel_control_is_playing, "FMOD::ChannelControl::isPlaying");
    bind(api.channel_get_current_sound, "FMOD::Channel::getCurrentSound");
    bind(api.sound_get_length, "FMOD::Sound::getLength");
    bind(api.sound_get_defaults, "FMOD::Sound::getDefaults");
    bind(api.sound_get_name, "FMOD::Sound::getName");
    bind(api.group_get_num_channels, "FMOD::ChannelGroup::getNumChannels");
    bind(api.group_get_channel, "FMOD::ChannelGroup::getChannel");
    bind(api.channel_get_system_object, "FMOD::ChannelControl::getSystemObject");
    bind(api.system_create_dsp_by_type, "FMOD::System::createDSPByType");
    bind(api.dsp_set_parameter_float, "FMOD::DSP::setParameterFloat");
    bind(api.channel_add_dsp, "FMOD::ChannelControl::addDSP");
    bind(api.channel_remove_dsp, "FMOD::ChannelControl::removeDSP");
    bind(api.dsp_release, "FMOD::DSP::release");
    bind(api.system_create_sound, "FMOD::System::createSound");
    bind(api.sound_get_format, "FMOD::Sound::getFormat");
    bind(api.sound_read_data, "FMOD::Sound::readData");
    bind(api.sound_release, "FMOD::Sound::release");
    bind(api.system_get_software_format, "FMOD::System::getSoftwareFormat");
    bind(api.channel_get_dsp_clock, "FMOD::ChannelControl::getDSPClock");
    bind(api.channel_control_get_delay, "FMOD::ChannelControl::getDelay");
    bind(api.channel_control_set_delay, "FMOD::ChannelControl::setDelay");
    bind(api.channel_stop, "FMOD::ChannelControl::stop");

    AudioProviderApiTable provider{};
    bind(provider.load_bgm, "AudioProvider::loadBGM");
    bind(provider.play_bgm, "AudioProvider::playBGM");
    bind(provider.unload_bgm, "AudioProvider::unloadBGM");
    bind(provider.set_bgm_paused, "AudioProvider::setBGMPaused");
    bind(provider.set_bgm_volume, "AudioProvider::setBGMVolume");
    bind(provider.get_bgm_position, "AudioProvider::getBGMPosition");
    bind(provider.set_bgm_position, "AudioProvider::setBGMPosition");
    bind(provider.play_sfx, "AudioProvider::playSFX");
    bind(provider.stop_sfx, "AudioProvider::stopSFX");
    bind(provider.preload_sfx, "AudioProvider::preloadSFX");
    bind(provider.set_sfx_volume, "AudioProvider::setSFXVolume");
    bind(provider.preload_sfx_internal, "AudioProvider::preloadSFXInternal");
    bind(provider.schedule_sfx, "AudioProvider::scheduleSFX");

    if (!api.basic_ready() || !api.channel_get_current_sound || !api.sound_get_length ||
        !api.sound_get_defaults || !provider.get_bgm_position || !provider.set_bgm_position ||
        !provider.set_bgm_paused) {
        if (logger_) logger_->log(ARK_LOG_WARN, "FmodAudio", "Static BGM bindings failed verification");
        return false;
    }

    bind_api_table(api);
    bind_provider_table(provider, true);
    baseline_provider_layout_ = true;
    static_bgm_ = true;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "FmodAudio",
                     "Verified static FMOD and AudioProvider bindings: bgm=" +
                         std::string(provider.bgm_ready() ? "1" : "0") +
                         " sfx=" + (provider.sfx_ready() ? "1" : "0") +
                         " schedule=" + (provider.schedule_sfx ? "1" : "0") +
                         " waveform=" + ((api.system_create_sound && api.sound_read_data) ? "1" : "0"));
    }
    return true;
}

bool FmodAudioService::bind_game_image(const core::IBinaryImage& image) {
    static_bgm_ = false;
    image_ = &image;
    bindings_.set_from_image(image);
    image_base_.store(bindings::has_baseline_game_layout(image) ? image.base_address() : 0,
                      std::memory_order_release);
    const auto profile = image.binding_profile();
    if (profile && profile->find_symbol("AudioProvider::getBGMPosition")) {
        return image_base_.load(std::memory_order_acquire) && bind_static_bgm(image);
    }
    ensure_symbols_resolved();
    return ready();
}

void FmodAudioService::set_provider_override(void* audio_provider_ptr) noexcept {
    provider_override_.store(audio_provider_ptr, std::memory_order_release);
}

bool FmodAudioService::install_provider_hooks(core::NativeHookRegistry& registry) {
    ensure_symbols_resolved();
    if (!registry.is_inline_hooking_available()) return false;
    if (!provider_api_.load_bgm && !provider_api_.play_bgm && !provider_api_.unload_bgm &&
        !provider_api_.preload_sfx_internal) {
        return false;
    }

    registry_ = &registry;

    ArkHookResult res{};
    if (!load_bgm_hook_ && provider_api_.load_bgm) {
        if (auto lease = DetourSlots::LoadBgmPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(provider_api_.load_bgm),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            load_bgm_hook_ = res.handle;
            slots_->load_bgm_lease = std::move(lease);
        }
    }
    res = {};
    if (!play_bgm_hook_ && provider_api_.play_bgm) {
        if (auto lease = DetourSlots::PlayBgmPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(provider_api_.play_bgm),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            play_bgm_hook_ = res.handle;
            slots_->play_bgm_lease = std::move(lease);
        }
    }
    res = {};
    if (!unload_bgm_hook_ && gameplay_bgm_layout_verified_ && provider_api_.unload_bgm) {
        if (auto lease = DetourSlots::UnloadBgmPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(provider_api_.unload_bgm),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            unload_bgm_hook_ = res.handle;
            slots_->unload_bgm_lease = std::move(lease);
        }
    }
    res = {};
    if (!preload_sfx_internal_hook_ && provider_api_.preload_sfx_internal) {
        if (auto lease = DetourSlots::PreloadSfxPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(provider_api_.preload_sfx_internal),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            preload_sfx_internal_hook_ = res.handle;
            slots_->preload_sfx_lease = std::move(lease);
        }
    }

    const auto* schedule_entry = reinterpret_cast<const void*>(provider_api_.schedule_sfx);
    std::array<uint8_t, 16> schedule_prefix{};
    const bool schedule_verified = schedule_entry && (static_bgm_ || (image_
        ? image_->read_pristine_code(reinterpret_cast<uintptr_t>(schedule_entry),
                                     schedule_prefix.data(), schedule_prefix.size()) &&
            bindings::AudioProviderView::matches_schedule_code(schedule_prefix.data())
        : bindings::AudioProviderView::matches_schedule_code(schedule_entry)));
    const bool delay_api_ready =
        (api_.channel_get_delay && api_.channel_set_delay) ||
        (api_.channel_control_get_delay && api_.channel_control_set_delay);
    if (!schedule_sfx_hook_ && gameplay_bgm_layout_verified_ && bindings_.get().verified_layout &&
        api_.basic_ready() && api_.channel_get_current_sound && api_.sound_get_defaults &&
        api_.channel_get_system_object && api_.system_get_software_format && api_.channel_get_dsp_clock &&
        delay_api_ready && api_.channel_stop &&
        schedule_verified) {
        if (auto lease = DetourSlots::ScheduleSfxPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio", reinterpret_cast<uintptr_t>(schedule_entry),
                                                   false, nullptr, lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            schedule_sfx_hook_ = res.handle;
            slots_->schedule_sfx_lease = std::move(lease);
        }
    }

    if (logger_) {
        logger_->log(provider_hooks_installed() ? ARK_LOG_INFO : ARK_LOG_WARN, "FmodAudio",
                     "Installed audio provider lifecycle hooks: loadBGM=" +
                         std::string(load_bgm_hook_ ? "1" : "0") +
                         " playBGM=" + (play_bgm_hook_ ? "1" : "0") +
                         " unloadBGM=" + (unload_bgm_hook_ ? "1" : "0") +
                         " preloadSFXInternal=" + (preload_sfx_internal_hook_ ? "1" : "0") +
                         " scheduleSFX=" + (schedule_sfx_hook_ ? "1" : "0"));
    }
    return provider_hooks_installed();
}

bool FmodAudioService::install_essential_vfs_redirect_hooks(core::NativeHookRegistry& registry) {
    ensure_symbols_resolved();
    if (!registry.is_inline_hooking_available() &&
        !registry.is_safe_mode_essential_inline_hooking_available()) {
        return false;
    }
    if (!provider_api_.load_bgm && !provider_api_.preload_sfx_internal) {
        return false;
    }

    registry_ = &registry;

    ArkHookResult res{};
    if (!load_bgm_hook_ && provider_api_.load_bgm) {
        if (auto lease = DetourSlots::LoadBgmPool::acquire(this);
            lease && registry.hook_inline_essential("ark:fmod_audio",
                                                    reinterpret_cast<uintptr_t>(provider_api_.load_bgm),
                                                    /*is_rva=*/false, nullptr,
                                                    lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            load_bgm_hook_ = res.handle;
            slots_->load_bgm_lease = std::move(lease);
        }
    }
    res = {};
    if (!preload_sfx_internal_hook_ && provider_api_.preload_sfx_internal) {
        if (auto lease = DetourSlots::PreloadSfxPool::acquire(this);
            lease && registry.hook_inline_essential("ark:fmod_audio",
                                                    reinterpret_cast<uintptr_t>(provider_api_.preload_sfx_internal),
                                                    /*is_rva=*/false, nullptr,
                                                    lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            preload_sfx_internal_hook_ = res.handle;
            slots_->preload_sfx_lease = std::move(lease);
        }
    }

    const bool ok = load_bgm_hook_ != 0 || preload_sfx_internal_hook_ != 0;
    if (logger_) {
        logger_->log(ok ? ARK_LOG_INFO : ARK_LOG_WARN, "FmodAudio",
                     "Installed Safe Mode essential VFS audio redirect hooks: loadBGM=" +
                         std::string(load_bgm_hook_ ? "1" : "0") +
                         " preloadSFXInternal=" + (preload_sfx_internal_hook_ ? "1" : "0"));
    }
    return ok;
}

void FmodAudioService::uninstall_provider_hooks() {
    if (registry_) {
        if (load_bgm_hook_) registry_->unhook(load_bgm_hook_, "ark:fmod_audio");
        if (play_bgm_hook_) registry_->unhook(play_bgm_hook_, "ark:fmod_audio");
        if (unload_bgm_hook_) registry_->unhook(unload_bgm_hook_, "ark:fmod_audio");
        if (preload_sfx_internal_hook_) registry_->unhook(preload_sfx_internal_hook_, "ark:fmod_audio");
        if (schedule_sfx_hook_) registry_->unhook(schedule_sfx_hook_, "ark:fmod_audio");
    }
    load_bgm_hook_ = 0;
    play_bgm_hook_ = 0;
    unload_bgm_hook_ = 0;
    preload_sfx_internal_hook_ = 0;
    schedule_sfx_hook_ = 0;
    bgm_override_rate_.store(0.0f, std::memory_order_release);
    clear_scheduled_sfx();
    registry_ = nullptr;
    if (slots_) {
        slots_->load_bgm_lease.release();
        slots_->play_bgm_lease.release();
        slots_->unload_bgm_lease.release();
        slots_->preload_sfx_lease.release();
        slots_->schedule_sfx_lease.release();
    }
}

uint64_t FmodAudioService::add_sfx_path_resolver(std::string_view owner_mod_id,
                                                 SfxPathResolverFn resolver,
                                                 int32_t priority) {
    if (!resolver) return 0;
    std::lock_guard lock(sfx_resolver_mutex_);
    const uint64_t id = next_sfx_resolver_id_++;
    sfx_resolvers_.push_back(SfxResolverEntry{id, std::string(owner_mod_id), priority, std::move(resolver)});
    std::stable_sort(sfx_resolvers_.begin(), sfx_resolvers_.end(),
                     [](const SfxResolverEntry& a, const SfxResolverEntry& b) {
                         return a.priority > b.priority;
                     });
    has_sfx_resolvers_.store(true, std::memory_order_release);
    return id;
}

bool FmodAudioService::remove_sfx_path_resolver(uint64_t resolver_id) {
    if (resolver_id == 0) return false;
    std::lock_guard lock(sfx_resolver_mutex_);
    const size_t before = sfx_resolvers_.size();
    sfx_resolvers_.erase(
        std::remove_if(sfx_resolvers_.begin(), sfx_resolvers_.end(),
                       [resolver_id](const SfxResolverEntry& e) { return e.id == resolver_id; }),
        sfx_resolvers_.end());
    has_sfx_resolvers_.store(!sfx_resolvers_.empty(), std::memory_order_release);
    return sfx_resolvers_.size() != before;
}

size_t FmodAudioService::unregister_mod(std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return 0;
    size_t removed = 0;
    {
        std::lock_guard lock(sfx_resolver_mutex_);
        const size_t before = sfx_resolvers_.size();
        sfx_resolvers_.erase(
            std::remove_if(sfx_resolvers_.begin(), sfx_resolvers_.end(),
                           [owner_mod_id](const SfxResolverEntry& e) { return e.owner_mod_id == owner_mod_id; }),
            sfx_resolvers_.end());
        removed += (before - sfx_resolvers_.size());
        has_sfx_resolvers_.store(!sfx_resolvers_.empty(), std::memory_order_release);

        const size_t before_ovr = bgm_overrides_.size();
        bgm_overrides_.erase(
            std::remove_if(bgm_overrides_.begin(), bgm_overrides_.end(),
                           [owner_mod_id](const BgmSourceOverride& o) { return o.owner_mod_id == owner_mod_id; }),
            bgm_overrides_.end());
        removed += (before_ovr - bgm_overrides_.size());
    }
    if (release_bgm_control(owner_mod_id)) {
        ++removed;
    }
    {
        std::lock_guard lock(waveform_mutex_);
        for (auto it = pending_waveforms_.begin(); it != pending_waveforms_.end();) {
            if (it->second.owner_mod_id == owner_mod_id) {
                if (auto* disp = dispatcher_.load(std::memory_order_acquire)) {
                    (void)disp->cancel(it->second.completion_task);
                }
                it = pending_waveforms_.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
        std::erase_if(waveform_queue_, [this](const PendingWaveformJob& job) {
            return !pending_waveforms_.contains(job.req_id);
        });
    }
    return removed;
}

std::string FmodAudioService::resolve_sfx_path(std::string_view raw_path) const {
    if (raw_path.empty()) return {};
    if (has_sfx_resolvers_.load(std::memory_order_acquire)) {
        std::vector<SfxResolverEntry> snap;
        {
            std::lock_guard lock(sfx_resolver_mutex_);
            snap = sfx_resolvers_;
        }
        std::string current(raw_path);
        for (const auto& entry : snap) {
            if (!entry.fn) continue;
            if (auto next = entry.fn(current); next && !next->empty()) {
                if (*next != current && logger_ &&
                    diag_sfx_rewrite_logs_.fetch_add(1, std::memory_order_relaxed) < 24) {
                    logger_->log(ARK_LOG_INFO, "FmodAudio",
                                 "SFX resolver (" + entry.owner_mod_id + "): '" + current + "' -> '" + *next + "'");
                }
                return std::move(*next);
            }
        }
    }
    if (auto resolved = resolve_vfs_audio_path(raw_path); !resolved.empty()) return resolved;
    return std::string(raw_path);
}

std::string FmodAudioService::resolve_vfs_audio_path(std::string_view path) const {
    if (!vfs_ || path.empty()) return {};
    constexpr std::string_view android_asset_uri = "file:///android_asset/";
    if (path.starts_with(android_asset_uri)) {
        path.remove_prefix(android_asset_uri.size());
    } else if ((path.starts_with('/') && !path.starts_with("///android_asset/")) ||
               path.find("://") != std::string_view::npos) {
        return {};
    }
    if (const auto resolved = vfs_->resolve(path); resolved && !resolved->is_virtual_alias) {
        return resolved->host_path;
    }
    return {};
}

bool FmodAudioService::is_song_audio_path(std::string_view path) noexcept {
    if (path.empty()) return false;
    if (path.find("audio/bgm") != std::string_view::npos ||
        path.find("preview.") != std::string_view::npos) {
        return false;
    }
    return path.starts_with("songs/") ||
           path.starts_with("cb/") ||
           path.find("/cb/") != std::string_view::npos ||
           path.find("/songs/") != std::string_view::npos ||
           path.find("/ark_asset_store/") != std::string_view::npos ||
           path.find("/arkmodloader/") != std::string_view::npos;
}

void FmodAudioService::ensure_symbols_resolved() {
    if (!image_ || (ready() && provider_ready())) return;
    const bindings::PlatformBindings platform(*image_);
    if (!api_.basic_ready()) {
        const auto module = platform.platform_symbol("fmod_lib");
        if (!module.empty() && image_->find_module_base(module)) {
            resolve_from_loader([&](const char* sym) { return image_->find_module_symbol(module, sym); });
        }
    }
    if (provider_ready()) return;
    const auto module = platform.platform_symbol("audio_provider_lib");
    if (module.empty() || !image_->find_module_base(module)) return;

    AudioProviderApiTable provider{};
    const auto bind = [&]<typename Fn>(Fn& fn, std::string_view key) {
        const auto symbol = platform.platform_symbol(key);
        if (!symbol.empty()) fn = reinterpret_cast<Fn>(image_->find_module_symbol(module, symbol));
    };
    bind(provider.load_bgm, "audio_provider_load_bgm");
    bind(provider.play_bgm, "audio_provider_play_bgm");
    bind(provider.unload_bgm, "audio_provider_unload_bgm");
    bind(provider.set_bgm_paused, "audio_provider_set_bgm_paused");
    bind(provider.set_bgm_volume, "audio_provider_set_bgm_volume");
    bind(provider.get_bgm_position, "audio_provider_get_bgm_position");
    bind(provider.set_bgm_position, "audio_provider_set_bgm_position");
    bind(provider.play_sfx, "audio_provider_play_sfx");
    bind(provider.stop_sfx, "audio_provider_stop_sfx");
    bind(provider.preload_sfx, "audio_provider_preload_sfx");
    bind(provider.set_sfx_volume, "audio_provider_set_sfx_volume");
    bind(provider.preload_sfx_internal, "audio_provider_preload_sfx_internal");
    bind(provider.schedule_sfx, "audio_provider_schedule_sfx");

    const auto& b = bindings_.get();
    baseline_provider_layout_ = image_->supports_native_game_abi() && platform.uses_baseline_audio_provider();
    const bool verified = baseline_provider_layout_ &&
        bindings::AudioProviderView::matches_baseline_get_position_code(
            reinterpret_cast<const void*>(provider.get_bgm_position), b);
    bind_provider_table(provider, verified);
}

void* FmodAudioService::resolve_audio_provider() const noexcept {
    if (void* ovr = provider_override_.load(std::memory_order_acquire)) {
        return ovr;
    }
    if (void* live = live_provider_.load(std::memory_order_acquire)) {
        return live;
    }
    const uintptr_t base = image_base_.load(std::memory_order_acquire);
    if (base == 0) return nullptr;
    const auto& b = bindings_.get();
    return bindings::GameManagerView::from_audio_global(base, b).audio_manager().audio_provider().raw();
}

void* FmodAudioService::resolve_active_channel_group() const noexcept {
    if (image_ && !baseline_provider_layout_) return nullptr;
    void* provider = resolve_audio_provider();
    if (!provider) return nullptr;
    return bindings::AudioProviderView(provider, bindings_.get()).channel_group();
}

void FmodAudioService::forget_song() {
    cached_group_.store(nullptr, std::memory_order_release);
    cached_channel_.store(nullptr, std::memory_order_release);
    base_frequency_.store(0.0f, std::memory_order_release);
    applied_rate_.store(-1.0f, std::memory_order_release);
    pitch_dsp_channel_.store(nullptr, std::memory_order_release);
    pitch_dsp_.store(nullptr, std::memory_order_release);
    pitch_dsp_stage2_.store(nullptr, std::memory_order_release);
    last_pitch_dsp_stages_.store(0, std::memory_order_release);
    rate_fallback_active_.store(false, std::memory_order_release);
    std::lock_guard lock(rate_diag_mutex_);
    last_rate_diag_code_.clear();
}

void FmodAudioService::invalidate_channel() {
    cached_channel_.store(nullptr, std::memory_order_release);
    base_frequency_.store(0.0f, std::memory_order_release);
    applied_rate_.store(-1.0f, std::memory_order_release);
    pitch_dsp_channel_.store(nullptr, std::memory_order_release);
    pitch_dsp_.store(nullptr, std::memory_order_release);
    pitch_dsp_stage2_.store(nullptr, std::memory_order_release);
}

void FmodAudioService::detach_pitch_dsp_slot(void* channel, std::atomic<void*>& slot) noexcept {
    void* dsp = slot.exchange(nullptr, std::memory_order_acq_rel);
    if (!dsp) return;
    if (api_.dsp_set_parameter_float) {
        (void)api_.dsp_set_parameter_float(dsp, kPitchShiftPitch, 1.0f);
    }
    if (channel && api_.channel_remove_dsp) {
        (void)api_.channel_remove_dsp(channel, dsp);
        if (api_.dsp_release) {
            (void)api_.dsp_release(dsp);
        }
    }
}

void FmodAudioService::set_pitch_preserve(bool enabled) noexcept {
    if (pitch_preserve_.exchange(enabled, std::memory_order_acq_rel) == enabled) return;
    if (!enabled) {
        void* ch = pitch_dsp_channel_.exchange(nullptr, std::memory_order_acq_rel);
        detach_pitch_dsp_slot(ch, pitch_dsp_stage2_);
        detach_pitch_dsp_slot(ch, pitch_dsp_);
    }
    applied_rate_.store(-1.0f, std::memory_order_release);
}

float FmodAudioService::source_rate(int slot) const noexcept {
    const float rate = slot == 0 ? bgm_override_rate_.load(std::memory_order_acquire) : 0.0f;
    return rate > 0.0f ? rate : 1.0f;
}

AudioRateStatus FmodAudioService::rate_status() const {
    AudioRateStatus st{};
    st.requested_rate = requested_rate_.load(std::memory_order_acquire);
    st.applied_rate = effective_song_rate();
    const float rendered = bgm_override_rate_.load(std::memory_order_acquire);
    st.source_override = rendered > 0.0f;
    st.source_rate = st.source_override ? rendered : 1.0f;
    st.pitch_dsp_stages = last_pitch_dsp_stages_.load(std::memory_order_acquire);
    st.pitch_preserve = pitch_preserve_.load(std::memory_order_acquire);
    st.fallback_active = rate_fallback_active_.load(std::memory_order_acquire);
    std::lock_guard lock(rate_diag_mutex_);
    st.diagnostic_code = last_rate_diag_code_;
    return st;
}

int FmodAudioService::compute_pitch_dsp_stages(float rate,
                                               float& out_stage1,
                                               float& out_stage2) noexcept {
    out_stage1 = 1.0f;
    out_stage2 = 1.0f;
    if (!std::isfinite(rate) || rate <= 0.0f) return 0;
    const float clamped = std::clamp(rate, kMinPlaybackRate, kMaxPlaybackRate);
    if (std::fabs(clamped - 1.0f) < 1e-4f) {
        return 0;
    }
    const float total_pitch = 1.0f / clamped;
    // FMOD PitchShift DSP clamps pitch strictly to [0.5, 2.0].
    // Rates in [0.50, 2.00] need 1 stage; rates in [0.25, 0.50) or (2.00, 2.50] cascade 2 equal sqrt stages.
    if (total_pitch >= 0.5f - 1e-4f && total_pitch <= 2.0f + 1e-4f) {
        out_stage1 = std::clamp(total_pitch, 0.5f, 2.0f);
        return 1;
    }
    const float per_stage = std::clamp(std::sqrt(total_pitch), 0.5f, 2.0f);
    out_stage1 = per_stage;
    out_stage2 = per_stage;
    return 2;
}

void FmodAudioService::set_desired_song_rate(float rate) {
    if (!std::isfinite(rate) || rate <= 0.0f) return;
    const float clamped = std::clamp(rate, kMinPlaybackRate, kMaxPlaybackRate);
    requested_rate_.store(clamped, std::memory_order_release);
    const auto previous = desired_song_rate_.exchange(clamped, std::memory_order_acq_rel);
    if (sync_active_song_rate() && previous != clamped && schedule_sfx_hook_) {
        if (auto* provider = resolve_audio_provider()) {
            auto* channel = bindings::AudioProviderView(provider, bindings_.get()).bgm_channel_at(0);
            uint32_t pos = 0;
            if (has_scheduled_sfx(provider, channel) &&
                api_.channel_get_position(channel, &pos, FmodApiTable::kTimeUnitMs) == 0 && pos <= INT32_MAX) {
                retime_scheduled_sfx(provider, channel, scale_ms(static_cast<int32_t>(pos), source_rate()), false);
            }
        }
    }
}

bool FmodAudioService::sync_active_song_rate() {
    if (provider_hooks_installed() && !song_audio_active_.load(std::memory_order_acquire)) {
        return false; // Never re-tune menu / title BGM
    }
    return set_active_bgm_rate(desired_song_rate_.load(std::memory_order_acquire));
}

void FmodAudioService::on_load_bgm_post(void* provider, const char* path, int slot) {
    if (provider) {
        live_provider_.store(provider, std::memory_order_release);
    }
    const std::string_view path_sv = path ? std::string_view(path) : std::string_view{};
    const bool is_song = is_song_audio_path(path_sv);
    if (slot == 0 || is_song) {
        song_audio_active_.store(is_song, std::memory_order_release);
    }
    if (slot == 0 && schedule_sfx_hook_) clear_scheduled_sfx();
    if (logger_ && diag_load_logs_.fetch_add(1, std::memory_order_relaxed) < 24) {
        logger_->log(ARK_LOG_INFO, "FmodAudio",
                     "loadBGM(slot=" + std::to_string(slot) + ", " +
                         (is_song ? "song" : "menu") + "): " + std::string(path_sv));
    }
    forget_song();
    if (is_song) {
        const float rate = desired_song_rate_.load(std::memory_order_acquire);
        if (std::fabs(rate - 1.0f) > 1e-4f) {
            (void)set_active_bgm_rate(rate);
        }
    }
}

void FmodAudioService::on_play_bgm_post(void* provider, bool /*loop*/, int start_ms, int slot) {
    if (provider) {
        live_provider_.store(provider, std::memory_order_release);
    }
    // Native FMOD AudioProvider::playBGM takes (self, loop, channel, delay_ms),
    // so the BGM slot index arrives in arg2 (`start_ms`) when baseline/static bindings are active.
    const int effective_slot = (static_bgm_ || baseline_provider_layout_) ? start_ms : slot;
    if (effective_slot == 0 && song_audio_active_.load(std::memory_order_acquire)) {
        // playBGM creates/resumes a fresh channel inside slot 0's ChannelGroup; force rate re-application.
        invalidate_channel();
        const float rate = desired_song_rate_.load(std::memory_order_acquire);
        (void)set_active_bgm_rate(rate);
    }
}

bool FmodAudioService::apply_pitch_dsp_if_enabled(void* channel, float rate) {
    if (!channel || rate <= 0.0f) return true;
    if (!pitch_preserve_.load(std::memory_order_acquire)) {
        if (pitch_dsp_channel_.load(std::memory_order_acquire) == channel) {
            pitch_dsp_channel_.store(nullptr, std::memory_order_release);
            detach_pitch_dsp_slot(channel, pitch_dsp_stage2_);
            detach_pitch_dsp_slot(channel, pitch_dsp_);
        }
        return true;
    }
    if (!api_.channel_get_system_object || !api_.system_create_dsp_by_type ||
        !api_.dsp_set_parameter_float || !api_.channel_add_dsp) {
        return false;
    }

    float stage1_pitch = 1.0f;
    float stage2_pitch = 1.0f;
    const int stages = compute_pitch_dsp_stages(rate, stage1_pitch, stage2_pitch);
    if (stages <= 0) {
        if (pitch_dsp_channel_.load(std::memory_order_acquire) == channel) {
            pitch_dsp_channel_.store(nullptr, std::memory_order_release);
            detach_pitch_dsp_slot(channel, pitch_dsp_stage2_);
            detach_pitch_dsp_slot(channel, pitch_dsp_);
        }
        return std::isfinite(rate) && rate > 0.0f;
    }

    if (pitch_dsp_channel_.load(std::memory_order_acquire) != channel) {
        pitch_dsp_.store(nullptr, std::memory_order_release);
        pitch_dsp_stage2_.store(nullptr, std::memory_order_release);
        pitch_dsp_channel_.store(channel, std::memory_order_release);
    }

    void* sys = nullptr;
    auto ensure_stage = [&](std::atomic<void*>& slot, int dsp_index) -> void* {
        void* dsp = slot.load(std::memory_order_acquire);
        if (dsp) return dsp;
        if (!sys && (api_.channel_get_system_object(channel, &sys) != 0 || !sys)) return nullptr;
        if (api_.system_create_dsp_by_type(sys, kDspTypePitchShift, &dsp) != 0 || !dsp) return nullptr;
        if (api_.channel_add_dsp(channel, dsp_index, dsp) != 0) {
            if (api_.dsp_release) (void)api_.dsp_release(dsp);
            return nullptr;
        }
        (void)api_.dsp_set_parameter_float(dsp, kPitchShiftFftParam, kPitchShiftFftSize);
        slot.store(dsp, std::memory_order_release);
        return dsp;
    };

    void* dsp1 = ensure_stage(pitch_dsp_, 0);
    if (!dsp1) return false;
    bool ok = (api_.dsp_set_parameter_float(dsp1, kPitchShiftPitch, stage1_pitch) == 0);

    if (stages >= 2) {
        void* dsp2 = ensure_stage(pitch_dsp_stage2_, 1);
        if (!dsp2) return false;
        ok = ok && (api_.dsp_set_parameter_float(dsp2, kPitchShiftPitch, stage2_pitch) == 0);
    } else if (pitch_dsp_stage2_.load(std::memory_order_acquire) != nullptr) {
        detach_pitch_dsp_slot(channel, pitch_dsp_stage2_);
    }
    return ok;
}

void* FmodAudioService::resolve_channel(void* channel_or_group) {
    if (!channel_or_group) return nullptr;
    ensure_symbols_resolved();

    void* prev_cached = cached_channel_.load(std::memory_order_acquire);
    void* resolved = channel_or_group;
    // Always query FMOD_CHANNELGROUP -> child FMOD_CHANNEL because Arcaea's
    // The audio provider reuses the same ChannelGroup* across song plays.
    // while allocating a fresh FMOD_CHANNEL* inside it.
    if (api_.group_get_num_channels && api_.group_get_channel) {
        int count = 0;
        const int rc_num = api_.group_get_num_channels(channel_or_group, &count);
        if (rc_num == 0) {
            if (count <= 0) {
                // Valid ChannelGroup with no active channel yet (e.g. between loadBGM and playBGM).
                // Never pass the ChannelGroup* itself to FMOD_Channel_* (produces rc=30 INVALID_HANDLE).
                return nullptr;
            }
            void* ch = nullptr;
            if (api_.group_get_channel(channel_or_group, 0, &ch) == 0 && ch != nullptr) {
                resolved = ch;
            } else {
                return nullptr;
            }
        }
    }

    if (prev_cached != resolved) {
        applied_rate_.store(-1.0f, std::memory_order_release);
        base_frequency_.store(0.0f, std::memory_order_release);
        pitch_dsp_.store(nullptr, std::memory_order_release);
        pitch_dsp_stage2_.store(nullptr, std::memory_order_release);
        pitch_dsp_channel_.store(nullptr, std::memory_order_release);
    }
    cached_group_.store(channel_or_group, std::memory_order_release);
    cached_channel_.store(resolved, std::memory_order_release);
    return resolved;
}

bool FmodAudioService::set_rate(void* channel_or_group, float rate) {
    return apply_channel_rate(channel_or_group, rate, 1.0f);
}

bool FmodAudioService::apply_channel_rate(void* channel_or_group, float rate, float rendered_rate) {
    ensure_symbols_resolved();
    if (!ready() || !channel_or_group || !std::isfinite(rate) || rate <= 0.0f) return false;
    const float clamped = std::clamp(rate, kMinPlaybackRate, kMaxPlaybackRate);
    requested_rate_.store(clamped, std::memory_order_release);

    for (int attempt = 0; attempt < 2; ++attempt) {
        void* ch = resolve_channel(channel_or_group);
        if (!ch) return false;

        if (std::fabs(applied_rate_.load(std::memory_order_acquire) - clamped) < 1e-4f &&
            !rate_fallback_active_.load(std::memory_order_acquire)) {
            return true; // Idempotent fast path (only after confirming live channel handle unchanged)
        }

        // Prefer the Sound's immutable authored PCM sample rate via FMOD_Sound_GetDefaults
        // so repeated set_rate / forget_song / playBGM / relaunch cycles NEVER compound frequency!
        float base_hz = 0.0f;
        if (api_.channel_get_current_sound && api_.sound_get_defaults) {
            void* sound = nullptr;
            if (api_.channel_get_current_sound(ch, &sound) == 0 && sound) {
                float def_hz = 0.0f;
                int prio = 0;
                if (api_.sound_get_defaults(sound, &def_hz, &prio) == 0 &&
                    std::isfinite(def_hz) && def_hz > 1000.0f) {
                    base_hz = def_hz;
                    base_frequency_.store(base_hz, std::memory_order_release);
                }
            }
        }
        if (base_hz <= 0.0f) {
            base_hz = base_frequency_.load(std::memory_order_acquire);
        }
        if (base_hz <= 0.0f) {
            float current_hz = 0.0f;
            const int rc_get = api_.channel_get_frequency(ch, &current_hz);
            if (rc_get != 0 || current_hz <= 0.0f) {
                // FMOD_ERR_INVALID_HANDLE (30) when resetting to 1.0x after scene exit/unloadBGM
                // simply means the native BGM channel has already been stopped/released.
                const bool benign_reset_invalid_handle =
                    (rc_get == 30) && (std::fabs(clamped - 1.0f) < 1e-4f);
                if (benign_reset_invalid_handle) {
                    invalidate_channel();
                    return false;
                }
                if (attempt == 1 && logger_ && diag_rate_logs_.fetch_add(1, std::memory_order_relaxed) < 32) {
                    char buf[160];
                    std::snprintf(buf, sizeof(buf),
                                  "set_rate(%.2f): getFrequency failed rc=%d hz=%.1f ch=%p grp=%p",
                                  clamped, rc_get, current_hz, ch, channel_or_group);
                    logger_->log(ARK_LOG_WARN, "FmodAudio", buf);
                }
                invalidate_channel();
                continue;
            }
            base_hz = current_hz;
            base_frequency_.store(base_hz, std::memory_order_release);
        }

        const float dsp_rate = clamped / rendered_rate;
        const float target_hz = base_hz * dsp_rate;
        const int rc_set = api_.channel_set_frequency(ch, target_hz);
        if (rc_set != 0) {
            if (attempt == 1 && logger_ && diag_rate_logs_.fetch_add(1, std::memory_order_relaxed) < 32) {
                char buf[160];
                std::snprintf(buf, sizeof(buf),
                              "set_rate(%.2f): setFrequency(%.1f) failed rc=%d ch=%p",
                              clamped, target_hz, rc_set, ch);
                logger_->log(ARK_LOG_WARN, "FmodAudio", buf);
            }
            invalidate_channel();
            continue;
        }

        float s1 = 1.0f, s2 = 1.0f;
        const int needed_stages = pitch_preserve_.load(std::memory_order_acquire)
            ? compute_pitch_dsp_stages(dsp_rate, s1, s2) : 0;
        const bool dsp_ok = apply_pitch_dsp_if_enabled(ch, dsp_rate);
        if (!dsp_ok && pitch_preserve_.load(std::memory_order_acquire) && dsp_rate > 2.0f + 1e-4f) {
            // Dual-stage PitchShift DSP failed for 2.01x-2.50x: safely roll back to 2.00x (1-stage 0.5x pitch).
            detach_pitch_dsp_slot(ch, pitch_dsp_stage2_);
            const float fallback_rate = std::clamp(2.0f * rendered_rate, kMinPlaybackRate, 2.0f);
            (void)api_.channel_set_frequency(ch, base_hz * (fallback_rate / rendered_rate));
            const bool fb_dsp_ok = apply_pitch_dsp_if_enabled(ch, fallback_rate / rendered_rate);
            applied_rate_.store(fallback_rate, std::memory_order_release);
            desired_song_rate_.store(fallback_rate, std::memory_order_release);
            last_pitch_dsp_stages_.store(fb_dsp_ok ? 1 : 0, std::memory_order_release);
            rate_fallback_active_.store(true, std::memory_order_release);
            {
                std::lock_guard lock(rate_diag_mutex_);
                last_rate_diag_code_ = "pitch_dsp_stage2_failed";
            }
            if (logger_) {
                char buf[192];
                std::snprintf(buf, sizeof(buf),
                              "set_rate(%.2f): dual-stage PitchShift DSP failed, rolled back safely to %.2fx",
                              clamped, fallback_rate);
                logger_->log(ARK_LOG_WARN, "FmodAudio", buf);
            }
            return false;
        }

        last_pitch_dsp_stages_.store(dsp_ok ? needed_stages : 0, std::memory_order_release);
        rate_fallback_active_.store(false, std::memory_order_release);
        {
            std::lock_guard lock(rate_diag_mutex_);
            last_rate_diag_code_.clear();
        }
        applied_rate_.store(clamped, std::memory_order_release);
        if (logger_ && diag_rate_logs_.fetch_add(1, std::memory_order_relaxed) < 32) {
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                          "set_rate(%.2f) OK: base=%.1f Hz -> target=%.1f Hz ch=%p",
                          clamped, base_hz, target_hz, ch);
            logger_->log(ARK_LOG_INFO, "FmodAudio", buf);
        }
        return true;
    }
    return false;
}

bool FmodAudioService::seek_ms(void* channel_or_group, int32_t ms) {
    if (!ready() || !channel_or_group) return false;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return false;
    const uint32_t clamped = ms < 0 ? 0u : static_cast<uint32_t>(ms);
    if (api_.channel_set_position(ch, clamped, FmodApiTable::kTimeUnitMs) != 0) {
        invalidate_channel();
        return false;
    }
    return true;
}

int32_t FmodAudioService::position_ms(void* channel_or_group) {
    if (!ready() || !channel_or_group) return 0;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return 0;
    uint32_t pos = 0;
    if (api_.channel_get_position(ch, &pos, FmodApiTable::kTimeUnitMs) != 0) {
        invalidate_channel();
        return 0;
    }
    return static_cast<int32_t>(pos);
}

int32_t FmodAudioService::song_length_ms(void* channel_or_group) {
    if (!api_.channel_get_current_sound || !api_.sound_get_length || !channel_or_group) return 0;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return 0;
    void* sound = nullptr;
    if (api_.channel_get_current_sound(ch, &sound) != 0 || !sound) return 0;
    uint32_t len = 0;
    if (api_.sound_get_length(sound, &len, FmodApiTable::kTimeUnitMs) != 0) return 0;
    return static_cast<int32_t>(len);
}

bool FmodAudioService::set_paused(void* channel_or_group, bool paused) {
    if (!ready() || !channel_or_group) return false;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return false;
    const int rc = api_.channel_control_set_paused ? api_.channel_control_set_paused(ch, paused)
                                                    : api_.channel_set_paused(ch, paused ? 1 : 0);
    if (rc != 0) {
        invalidate_channel();
        return false;
    }
    return true;
}

bool FmodAudioService::is_playing(void* channel_or_group) {
    if ((!api_.channel_is_playing && !api_.channel_control_is_playing) || !channel_or_group) return false;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return false;
    int playing = 0;
    bool native_playing = false;
    const int rc = api_.channel_control_is_playing ? api_.channel_control_is_playing(ch, &native_playing)
                                                    : api_.channel_is_playing(ch, &playing);
    if (rc != 0) {
        invalidate_channel();
        return false;
    }
    return native_playing || playing != 0;
}

bool FmodAudioService::acquire_bgm_control(std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return false;
    {
        std::lock_guard lock(bgm_control_mutex_);
        bgm_control_owner_.assign(owner_mod_id);
        bgm_control_active_.store(true, std::memory_order_release);
    }
    (void)stop_all_bgm();
    return true;
}

bool FmodAudioService::release_bgm_control(std::string_view owner_mod_id) {
    std::lock_guard lock(bgm_control_mutex_);
    if (!bgm_control_active_.load(std::memory_order_acquire)) return false;
    if (!owner_mod_id.empty() && bgm_control_owner_ != owner_mod_id) return false;
    bgm_control_owner_.clear();
    bgm_control_active_.store(false, std::memory_order_release);
    return true;
}

void FmodAudioService::release_all_bgm_control() {
    std::lock_guard lock(bgm_control_mutex_);
    bgm_control_owner_.clear();
    bgm_control_active_.store(false, std::memory_order_release);
}

void FmodAudioService::set_native_bgm_suppressed(bool suppressed) {
    native_bgm_suppressed_.store(suppressed, std::memory_order_release);
    if (suppressed) {
        (void)stop_all_bgm();
    }
}

std::string FmodAudioService::bgm_control_owner() const {
    std::lock_guard lock(bgm_control_mutex_);
    return bgm_control_owner_;
}

bool FmodAudioService::stop_all_bgm() {
    SdkBgmCallGuard guard;
    bool any = false;
    for (int ch = 0; ch < 8; ++ch) {
        const bool p = set_bgm_paused(true, ch);
        const bool v = set_bgm_volume(0.0f, ch);
        any = any || p || v;
    }
    return any;
}

bool FmodAudioService::load_bgm(std::string_view path, int channel) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.load_bgm || path.empty() || channel < 0) return false;
    if (static_bgm_ || gameplay_bgm_layout_verified_) {
        const size_t slot_count = bindings::AudioProviderView(prov, bindings_.get()).bgm_slot_count();
        if (slot_count > 0 && static_cast<size_t>(channel) >= slot_count) return false;
    }
    std::string owned(path);
    forget_song();
    SdkBgmCallGuard guard;
    try {
        provider_api_.load_bgm(prov, owned.c_str(), channel);
        return true;
    } catch (const std::exception& e) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "FmodAudio",
                         "load_bgm('" + owned + "', ch=" + std::to_string(channel) +
                             ") failed: " + std::string(e.what()));
        }
        return false;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::play_bgm(bool loop, int start_ms, int channel) {
    if (channel < 0) return false;
    void* prov = nullptr;
    if (static_bgm_) {
        prov = resolve_audio_provider();
        if (prov) {
            const bindings::AudioProviderView view(prov, bindings_.get());
            const size_t slot_count = view.bgm_slot_count();
            if (slot_count > 0 && static_cast<size_t>(channel) >= slot_count) {
                prov = nullptr;
            }
        }
    } else if (gameplay_bgm_layout_verified_) {
        prov = resolve_bgm_provider(channel);
    } else {
        prov = resolve_audio_provider();
    }
    if (!prov || !provider_api_.play_bgm) return false;
    SdkBgmCallGuard guard;
    try {
        if (static_bgm_ || baseline_provider_layout_) {
            // Native FMOD AudioProvider::playBGM signature is (self, loop, channel, delay_ms).
            provider_api_.play_bgm(prov, loop, channel, std::max(0, start_ms));
        } else {
            provider_api_.play_bgm(prov, loop, std::max(0, start_ms), channel);
        }
        return true;
    } catch (const std::exception& e) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "FmodAudio",
                         "play_bgm(ch=" + std::to_string(channel) + ") failed: " + std::string(e.what()));
        }
        return false;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::unload_bgm(int channel) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.unload_bgm || channel < 0) return false;
    if (channel == 0) {
        bgm_override_rate_.store(0.0f, std::memory_order_release);
        if (schedule_sfx_hook_) clear_scheduled_sfx();
    }
    forget_song();
    if (gameplay_bgm_layout_verified_) {
        const bindings::AudioProviderView view(prov, bindings_.get());
        const size_t slot_count = view.bgm_slot_count();
        if (slot_count > 0 &&
            (static_cast<size_t>(channel) >= slot_count ||
             view.bgm_sound_at(static_cast<size_t>(channel)) == nullptr)) {
            return true;
        }
    }
    SdkBgmCallGuard guard;
    try {
        provider_api_.unload_bgm(prov, channel);
        return true;
    } catch (const std::exception& e) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "FmodAudio",
                         "unload_bgm(ch=" + std::to_string(channel) + ") failed: " + std::string(e.what()));
        }
        return false;
    } catch (...) {
        return false;
    }
}

void* FmodAudioService::resolve_bgm_provider(int channel) const noexcept {
    if (channel < 0) return nullptr;
    void* provider = resolve_audio_provider();
    if (!provider) return nullptr;
    // Guard against indexing out-of-bounds or completely uninitialized BGM slots.
    if (static_bgm_) {
        const bindings::AudioProviderView view(provider, bindings_.get());
        const size_t slot_count = view.bgm_slot_count();
        if (slot_count > 0 && static_cast<size_t>(channel) >= slot_count) {
            return nullptr;
        }
        if (!view.bgm_sound_at(static_cast<size_t>(channel)) &&
            !view.bgm_channel_at(static_cast<size_t>(channel))) {
            return nullptr;
        }
    } else if (gameplay_bgm_layout_verified_) {
        const bindings::AudioProviderView view(provider, bindings_.get());
        const size_t slot_count = view.bgm_slot_count();
        if (slot_count > 0 &&
            (static_cast<size_t>(channel) >= slot_count ||
             (!view.bgm_sound_at(static_cast<size_t>(channel)) &&
              !view.bgm_channel_at(static_cast<size_t>(channel))))) {
            return nullptr;
        }
    }
    return provider;
}

bool FmodAudioService::set_bgm_paused(bool paused, int channel) {
    void* prov = resolve_bgm_provider(channel);
    if (!prov || !provider_api_.set_bgm_paused) return false;
    try {
        provider_api_.set_bgm_paused(prov, paused, channel);
        return true;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::set_bgm_volume(float volume, int channel) {
    void* prov = resolve_bgm_provider(channel);
    if (!prov || !provider_api_.set_bgm_volume || !std::isfinite(volume)) return false;
    try {
        provider_api_.set_bgm_volume(prov, std::clamp(volume, 0.0f, 2.0f), channel);
        return true;
    } catch (...) {
        return false;
    }
}

int32_t FmodAudioService::get_bgm_position(int channel) {
    void* prov = resolve_bgm_provider(channel);
    if (!prov || !provider_api_.get_bgm_position) return 0;
    try {
        return scale_ms(static_cast<int32_t>(provider_api_.get_bgm_position(prov, channel)), source_rate(channel));
    } catch (...) {
        return 0;
    }
}

bool FmodAudioService::set_bgm_position(int32_t pos_ms, int channel) {
    void* prov = resolve_bgm_provider(channel);
    if (!prov || !provider_api_.set_bgm_position) return false;
    try {
        provider_api_.set_bgm_position(prov, scale_ms(std::max(0, pos_ms), 1.0 / source_rate(channel)), channel);
        return true;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::seek_gameplay_bgm(int32_t pos_ms) {
    using Api = FmodApiTable;
    if (pos_ms < 0 || !gameplay_bgm_layout_verified_ || !provider_api_.set_bgm_position ||
        !api_.channel_get_position || !api_.channel_get_current_sound || !api_.sound_get_length) return false;
    void* provider = resolve_audio_provider();
    if (!provider) return false;

    void* channel = bindings::AudioProviderView(provider, bindings_.get()).bgm_channel_at(0);
    if (!channel) return false;

    void* sound = nullptr;
    uint32_t length = 0;
    uint32_t previous = 0;
    const auto target = static_cast<uint32_t>(scale_ms(pos_ms, 1.0 / source_rate()));
    if (api_.channel_get_current_sound(channel, &sound) != 0 || !sound ||
        api_.sound_get_length(sound, &length, Api::kTimeUnitMs) != 0 || target >= length ||
        api_.channel_get_position(channel, &previous, Api::kTimeUnitMs) != 0) return false;
    const bool retime_cues = has_scheduled_sfx(provider, channel);
    if (previous == target) {
        if (retime_cues) retime_scheduled_sfx(provider, channel, pos_ms, true);
        return true;
    }

    // The provider's native setter shifts cues by the unscaled delta. Use its verified
    // main channel when we can rebase the pending cues using the current playback rate.
    const auto set_position = [&](uint32_t pos) {
        if (retime_cues) return api_.channel_set_position(channel, pos, Api::kTimeUnitMs) == 0;
        provider_api_.set_bgm_position(provider, static_cast<int32_t>(pos), 0);
        return true;
    };
    if (!set_position(target)) return false;
    uint32_t current = 0;
    constexpr int64_t kPlaybackToleranceMs = 16;
    const bool read_back = api_.channel_get_position(channel, &current, Api::kTimeUnitMs) == 0;
    if (read_back && current != previous &&
        std::abs(static_cast<int64_t>(current) - target) <= kPlaybackToleranceMs) {
        if (retime_cues) retime_scheduled_sfx(provider, channel, pos_ms, true);
        return true;
    }

    if (!read_back || current != previous) {
        (void)set_position(previous);
    }
    return false;
}

void FmodAudioService::clear_gameplay_hit_sfx_history() {
    const auto& b = bindings_.get();
    const auto base = image_base_.load(std::memory_order_acquire);
    if (base && b.verified_layout && b.audio.hit_sfx_history_offset && b.audio.hold_sfx_history_offset) {
        bindings::GameManagerView::from_audio_global(base, b).audio_manager().clear_hit_sfx_history();
    }
}

void FmodAudioService::clear_scheduled_sfx() {
    std::lock_guard lock(scheduled_sfx_mutex_);
    scheduled_sfx_.clear();
    scheduled_sfx_provider_ = nullptr;
    scheduled_sfx_bgm_ = nullptr;
}

bool FmodAudioService::has_scheduled_sfx(void* provider, void* channel) const {
    if (!schedule_sfx_hook_ || !provider || !channel ||
        sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return false;
    const auto* dispatcher = dispatcher_.load(std::memory_order_acquire);
    if (dispatcher && !dispatcher->is_main_thread()) return false;
    std::lock_guard lock(scheduled_sfx_mutex_);
    return provider == scheduled_sfx_provider_ && channel == scheduled_sfx_bgm_ && !scheduled_sfx_.empty();
}

void FmodAudioService::record_scheduled_sfx(void* provider, size_t first, const std::vector<int32_t>& times) {
    const bindings::AudioProviderView view(provider, bindings_.get());
    const auto count = view.scheduled_voice_count();
    void* bgm = view.bgm_channel_at(0);
    if (!bgm || count < first || count - first != times.size()) return;
    {
        std::lock_guard lock(scheduled_sfx_mutex_);
        if (provider != scheduled_sfx_provider_ || bgm != scheduled_sfx_bgm_ || first == 0) {
            scheduled_sfx_.clear();
        }
        scheduled_sfx_provider_ = provider;
        scheduled_sfx_bgm_ = bgm;
        for (size_t i = 0; i < times.size(); ++i) {
            const auto voice = view.scheduled_voice_at(first + i);
            if (voice.channel && voice.sound) scheduled_sfx_.push_back({first + i, voice.channel, voice.sound, times[i]});
        }
    }
    uint32_t position = 0;
    if (desired_song_rate_.load(std::memory_order_acquire) != 1.0f &&
        api_.channel_get_position(bgm, &position, FmodApiTable::kTimeUnitMs) == 0 && position <= INT32_MAX) {
        retime_scheduled_sfx(provider, bgm, scale_ms(static_cast<int32_t>(position), source_rate()), false);
    }
}

void FmodAudioService::retime_scheduled_sfx(void* provider, void* bgm, int32_t position_ms, bool seek) {
    void* system = nullptr;
    int output_rate = 0, speaker_mode = 0, speakers = 0;
    uint64_t local_clock = 0, parent_clock = 0;
    if (api_.channel_get_system_object(bgm, &system) != 0 || !system ||
        api_.system_get_software_format(system, &output_rate, &speaker_mode, &speakers) != 0 ||
        output_rate <= 0 || api_.channel_get_dsp_clock(bgm, &local_clock, &parent_clock) != 0) return;

    const bindings::AudioProviderView view(provider, bindings_.get());
    const float rate = desired_song_rate_.load(std::memory_order_acquire);
    std::lock_guard lock(scheduled_sfx_mutex_);
    if (provider != scheduled_sfx_provider_ || bgm != scheduled_sfx_bgm_) return;
    for (const auto& cue : scheduled_sfx_) {
        const auto voice = view.scheduled_voice_at(cue.voice_index);
        if (voice.channel != cue.channel || voice.sound != cue.sound) continue;
        void* live_sound = nullptr;
        uint64_t start = 0, end = 0;
        int rc_delay = -1;
        if (api_.channel_control_get_delay) {
            bool stop = false;
            rc_delay = api_.channel_control_get_delay(voice.channel, &start, &end, &stop);
        } else if (api_.channel_get_delay) {
            int stop = 0;
            rc_delay = api_.channel_get_delay(voice.channel, &start, &end, &stop);
        }
        if (api_.channel_get_current_sound(voice.channel, &live_sound) != 0 || live_sound != cue.sound ||
            rc_delay != 0) continue;
        const auto delta = static_cast<int64_t>(cue.time_ms) - position_ms;
        if (start <= parent_clock || delta < 0) {
            if (seek) (void)api_.channel_stop(voice.channel);
            continue;
        }
        const auto samples = static_cast<uint64_t>(std::llround(static_cast<double>(delta) * output_rate / (rate * 1000.0)));
        if (samples > UINT64_MAX - parent_clock) continue;
        float frequency = 0.0f;
        if (api_.sound_get_defaults(voice.sound, &frequency, nullptr) == 0 && frequency > 0.0f) {
            (void)api_.channel_set_frequency(voice.channel, frequency * rate);
        }
        if (api_.channel_control_set_delay) {
            (void)api_.channel_control_set_delay(voice.channel, parent_clock + samples, 0, true);
        } else if (api_.channel_set_delay) {
            (void)api_.channel_set_delay(voice.channel, parent_clock + samples, 0, 1);
        }
    }
}

bool FmodAudioService::play_sfx_file(std::string_view path, bool loop, float volume) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.play_sfx || path.empty()) return false;
    std::string owned(path);
    const float v = std::isfinite(volume) ? std::clamp(volume, 0.0f, 4.0f) : 1.0f;
    try {
        // The provider's playSFX looks up `path` via std::map::at().
        // auto-preload once if not yet seen so un-preloaded custom/SpecialScene SFX never abort.
        if (provider_api_.preload_sfx) {
            bool already_preloaded = false;
            {
                std::lock_guard lock(sfx_resolver_mutex_);
                already_preloaded = preloaded_sfx_.contains(owned);
            }
            if (!already_preloaded) {
                provider_api_.preload_sfx(prov, owned.c_str());
                std::lock_guard lock(sfx_resolver_mutex_);
                preloaded_sfx_.insert(owned);
            }
        }
        provider_api_.play_sfx(prov, owned.c_str(), loop, false, v, 0, 0);
        return true;
    } catch (const std::exception& e) {
        {
            std::lock_guard lock(sfx_resolver_mutex_);
            preloaded_sfx_.erase(owned);
        }
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "FmodAudio",
                         "play_sfx_file('" + owned + "') failed: " + std::string(e.what()));
        }
        return false;
    } catch (...) {
        std::lock_guard lock(sfx_resolver_mutex_);
        preloaded_sfx_.erase(owned);
        return false;
    }
}

bool FmodAudioService::stop_sfx_file(std::string_view path) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.stop_sfx || path.empty()) return false;
    std::string owned(path);
    try {
        provider_api_.stop_sfx(prov, owned.c_str());
        return true;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::preload_sfx_file(std::string_view path) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.preload_sfx || path.empty()) return false;
    std::string owned(path);
    try {
        provider_api_.preload_sfx(prov, owned.c_str());
        {
            std::lock_guard lock(sfx_resolver_mutex_);
            preloaded_sfx_.insert(owned);
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::set_sfx_volume(std::string_view path, float volume) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.set_sfx_volume || path.empty() || !std::isfinite(volume)) return false;
    std::string owned(path);
    try {
        provider_api_.set_sfx_volume(prov, owned.c_str(), std::clamp(volume, 0.0f, 4.0f));
        return true;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::set_active_bgm_rate(float rate) {
    // The static provider exposes the current song in slot 0. Re-read it
    // after a relaunch instead of caching a group or retuning scheduled cues.
    if (static_bgm_) {
        const bindings::AudioProviderView provider(resolve_audio_provider(), bindings_.get());
        return apply_channel_rate(provider.bgm_channel_at(0), rate, source_rate());
    }
    void* grp = resolve_active_channel_group();
    if (!grp) return false;
    return apply_channel_rate(grp, rate, source_rate());
}

int32_t FmodAudioService::active_bgm_length_ms() {
    /* Prefer the provider's verified slot 0 BGM sound so scheduled SFX in the ChannelGroup never mask it. */
    if (api_.sound_get_length && gameplay_bgm_layout_verified_) {
        if (void* prov = resolve_audio_provider()) {
            void* slot_sound = bindings::AudioProviderView(prov, bindings_.get()).bgm_sound_at(0);
            if (slot_sound) {
                uint32_t len = 0;
                if (api_.sound_get_length(slot_sound, &len, FmodApiTable::kTimeUnitMs) == 0 &&
                    len > 0 && len <= 0x7FFFFFFFu) {
                    return scale_ms(static_cast<int32_t>(len), source_rate());
                }
            }
        }
    }
    if (void* grp = resolve_active_channel_group()) {
        const int32_t len = song_length_ms(grp);
        if (len > 0) return scale_ms(len, source_rate());
    }
    return 0;
}

int32_t FmodAudioService::loaded_song_length_ms(std::string_view song_id) {
    if (song_id.empty() || !api_.sound_get_name || !api_.sound_get_length || !gameplay_bgm_layout_verified_) return 0;
    void* provider = resolve_audio_provider();
    if (!provider) return 0;
    const bindings::AudioProviderView pv(provider, bindings_.get());
    const size_t slot_count = pv.bgm_slot_count();
    if (slot_count == 0) return 0;

    const std::string prefix = "/" + std::string(song_id);
    for (size_t i = 0; i < slot_count; ++i) {
        void* sound = pv.bgm_sound_at(i);
        if (!sound) continue;
        std::array<char, 1024> buffer{};
        if (api_.sound_get_name(sound, buffer.data(), static_cast<int>(buffer.size())) != 0) continue;
        const auto end_of_name = std::find(buffer.begin(), buffer.end(), '\0');
        const std::string_view path(buffer.data(), static_cast<size_t>(end_of_name - buffer.begin()));
        if (path.find(prefix + "/") == std::string_view::npos &&
            path.find(prefix + "_") == std::string_view::npos) continue;
        uint32_t length = 0;
        if (api_.sound_get_length(sound, &length, FmodApiTable::kTimeUnitMs) == 0 && length <= INT32_MAX) {
            return scale_ms(static_cast<int32_t>(length), source_rate(static_cast<int>(i)));
        }
    }
    return 0;
}

std::string FmodAudioService::build_waveform_cache_key(const WaveformRequest& req) {
    const std::string& base = req.cache_key_hint.empty() ? req.resolved_path : req.cache_key_hint;
    return base + "|" + std::to_string(std::clamp(req.bins, 16, 4096)) + "|" +
           (req.rms_mode ? "rms" : "peak") + "|" + std::to_string(req.start_ms) + ":" +
           std::to_string(req.end_ms);
}

std::optional<WaveformResult> FmodAudioService::lookup_waveform_cache(const std::string& key) {
    std::lock_guard lock(waveform_mutex_);
    auto it = waveform_cache_idx_.find(key);
    if (it == waveform_cache_idx_.end()) return std::nullopt;
    waveform_lru_.splice(waveform_lru_.begin(), waveform_lru_, it->second);
    WaveformResult hit = it->second->second;
    hit.cache_hit = true;
    return hit;
}

void FmodAudioService::store_waveform_cache(const std::string& key, const WaveformResult& res) {
    if (!res.ok) return;
    std::lock_guard lock(waveform_mutex_);
    auto it = waveform_cache_idx_.find(key);
    if (it != waveform_cache_idx_.end()) {
        it->second->second = res;
        it->second->second.cache_hit = false;
        waveform_lru_.splice(waveform_lru_.begin(), waveform_lru_, it->second);
        return;
    }
    waveform_lru_.emplace_front(key, res);
    waveform_lru_.front().second.cache_hit = false;
    waveform_cache_idx_[key] = waveform_lru_.begin();
    while (waveform_lru_.size() > kWaveformLruCapacity) {
        const std::string& evict = waveform_lru_.back().first;
        waveform_cache_idx_.erase(evict);
        waveform_lru_.pop_back();
    }
}

size_t FmodAudioService::waveform_cache_size() const {
    std::lock_guard lock(waveform_mutex_);
    return waveform_lru_.size();
}

bool FmodAudioService::decode_waveform_via_fmod(const WaveformRequest& req, WaveformResult& out) const {
    if (!api_.channel_get_system_object || !api_.system_create_sound ||
        !api_.sound_get_format || !api_.sound_read_data || !api_.sound_release ||
        !api_.sound_get_length) {
        return false;
    }
    void* ch = cached_channel_.load(std::memory_order_acquire);
    if (!ch && gameplay_bgm_layout_verified_) {
        if (void* prov = resolve_audio_provider()) {
            ch = bindings::AudioProviderView(prov, bindings_.get()).bgm_channel_at(0);
        }
    }
    if (!ch) return false;
    void* sys = nullptr;
    if (api_.channel_get_system_object(ch, &sys) != 0 || !sys) return false;

    void* sound = nullptr;
    if (api_.system_create_sound(sys, req.resolved_path.c_str(),
                                 kFmodModeOpenOnly | kFmodModeCreateStream, nullptr, &sound) != 0 ||
        !sound) {
        out.error = "FMOD failed to open audio stream";
        return false;
    }
    struct SoundGuard {
        int (*rel)(void*) = nullptr;
        void* s = nullptr;
        ~SoundGuard() { if (rel && s) (void)rel(s); }
    } guard{api_.sound_release, sound};

    int stype = 0, sfmt = 0, channels = 0, bits = 0;
    if (api_.sound_get_format(sound, &stype, &sfmt, &channels, &bits) != 0 || channels <= 0 || bits <= 0) {
        out.error = "FMOD failed to query audio format";
        return false;
    }
    float freq = 44100.0f;
    int prio = 0;
    if (api_.sound_get_defaults) {
        (void)api_.sound_get_defaults(sound, &freq, &prio);
    }
    if (!std::isfinite(freq) || freq < 1000.0f) freq = 44100.0f;

    uint32_t length_ms = 0;
    (void)api_.sound_get_length(sound, &length_ms, FmodApiTable::kTimeUnitMs);
    uint32_t length_pcm_bytes = 0;
    (void)api_.sound_get_length(sound, &length_pcm_bytes, 4u /* FMOD_TIMEUNIT_PCMBYTES */);

    const uint32_t bps = static_cast<uint32_t>(bits / 8);
    if (bps == 0 || bps > 4u) {
        out.error = "Unsupported FMOD PCM bit depth";
        return false;
    }
    const uint32_t frame_bytes = bps * static_cast<uint32_t>(channels);
    const uint64_t est_frames = (length_pcm_bytes >= frame_bytes)
        ? (length_pcm_bytes / frame_bytes)
        : static_cast<uint64_t>((static_cast<double>(length_ms) * static_cast<double>(freq)) / 1000.0);
    const uint64_t total_frames = std::max<uint64_t>(1ull, est_frames);

    const int32_t bin_count = std::clamp(req.bins, 16, 4096);
    const int32_t dur_ms = static_cast<int32_t>(std::min<uint32_t>(length_ms, static_cast<uint32_t>(INT32_MAX)));
    const int32_t start_ms = std::clamp(req.start_ms, 0, dur_ms);
    const int32_t end_ms = (req.end_ms >= 0) ? std::clamp(req.end_ms, start_ms, dur_ms) : dur_ms;
    const uint64_t start_frame = std::min<uint64_t>((static_cast<uint64_t>(start_ms) * static_cast<uint64_t>(freq)) / 1000ull, total_frames);
    uint64_t end_frame = std::min<uint64_t>((static_cast<uint64_t>(end_ms) * static_cast<uint64_t>(freq)) / 1000ull, total_frames);
    if (end_frame <= start_frame) end_frame = total_frames;
    const uint64_t range_frames = std::max<uint64_t>(1ull, end_frame - start_frame);

    std::vector<double> accum(static_cast<size_t>(bin_count), 0.0);
    std::vector<uint64_t> counts(static_cast<size_t>(bin_count), 0ull);
    std::vector<uint8_t> chunk(32768u);
    uint64_t cur_frame = 0;
    const bool is_fmod_float = (sfmt == 5 /* FMOD_SOUND_FORMAT_PCMFLOAT */);

    while (cur_frame < end_frame) {
        uint32_t got = 0;
        const int rc = api_.sound_read_data(sound, chunk.data(), static_cast<uint32_t>(chunk.size()), &got);
        if (got == 0) break;
        const uint64_t got_frames = got / frame_bytes;
        for (uint64_t f = 0; f < got_frames; ++f, ++cur_frame) {
            if (cur_frame < start_frame) continue;
            if (cur_frame >= end_frame) break;
            const uint8_t* fp = chunk.data() + static_cast<size_t>(f * frame_bytes);
            double amp = 0.0;
            for (int c = 0; c < channels; ++c) {
                const uint8_t* sp = fp + static_cast<size_t>(c * static_cast<int>(bps));
                double s = 0.0;
                if (is_fmod_float && bps == 4u) {
                    float fv = 0.0f;
                    std::memcpy(&fv, sp, sizeof(float));
                    s = std::isfinite(fv) ? std::clamp(static_cast<double>(fv), -1.0, 1.0) : 0.0;
                } else if (bps == 2u) {
                    s = static_cast<double>(static_cast<int16_t>(read_u16_le(sp))) / 32768.0;
                } else if (bps == 1u) {
                    s = (static_cast<double>(sp[0]) - 128.0) / 128.0;
                } else if (bps == 3u) {
                    int32_t v = static_cast<int32_t>(sp[0]) | (static_cast<int32_t>(sp[1]) << 8) |
                                (static_cast<int32_t>(sp[2]) << 16);
                    if (v & 0x800000) v |= ~0xFFFFFF;
                    s = static_cast<double>(v) / 8388608.0;
                } else {
                    s = static_cast<double>(static_cast<int32_t>(read_u32_le(sp))) / 2147483648.0;
                }
                const double a = std::fabs(s);
                if (req.rms_mode) amp += a * a;
                else if (a > amp) amp = a;
            }
            if (req.rms_mode) amp /= static_cast<double>(channels);
            const size_t bidx = std::min<size_t>(
                static_cast<size_t>(((cur_frame - start_frame) * static_cast<uint64_t>(bin_count)) / range_frames),
                static_cast<size_t>(bin_count - 1));
            if (req.rms_mode) {
                accum[bidx] += amp;
                counts[bidx] += 1u;
            } else if (amp > accum[bidx]) {
                accum[bidx] = amp;
            }
        }
        if (rc != 0) break;
    }

    out.bins.resize(static_cast<size_t>(bin_count), 0.0f);
    double max_val = 0.0;
    for (int32_t i = 0; i < bin_count; ++i) {
        const size_t idx = static_cast<size_t>(i);
        const double v = req.rms_mode
            ? (counts[idx] > 0 ? std::sqrt(accum[idx] / static_cast<double>(counts[idx])) : 0.0)
            : accum[idx];
        out.bins[idx] = static_cast<float>(std::clamp(v, 0.0, 1.0));
        if (v > max_val) max_val = v;
    }
    if (max_val > 1e-6 && max_val < 0.999) {
        const float inv = static_cast<float>(1.0 / max_val);
        for (float& b : out.bins) b = std::clamp(b * inv, 0.0f, 1.0f);
    }
    out.ok = true;
    out.duration_ms = dur_ms;
    out.sample_rate = static_cast<int32_t>(freq);
    out.channels = channels;
    return true;
}

WaveformResult FmodAudioService::decode_waveform_sync(const WaveformRequest& req) {
    WaveformResult res{};
    if (req.resolved_path.empty()) {
        res.error = "Audio path is empty";
        return res;
    }
    const std::string key = build_waveform_cache_key(req);
    if (auto cached = lookup_waveform_cache(key)) {
        return *cached;
    }

    if (decode_wav_waveform(req, res)) {
        store_waveform_cache(key, res);
        return res;
    }
    if (res.error.empty() && decode_waveform_via_fmod(req, res)) {
        store_waveform_cache(key, res);
        return res;
    }
    if (res.error.empty()) {
        res.error = "Audio decoder unavailable for this format on current platform";
    }
    return res;
}

void FmodAudioService::ensure_waveform_worker_locked() {
    if (!waveform_worker_.joinable()) {
        waveform_stop_ = false;
        waveform_worker_ = std::thread([this]() { waveform_worker_loop(); });
    }
}

void FmodAudioService::waveform_worker_loop() {
    while (true) {
        PendingWaveformJob job;
        {
            std::unique_lock lock(waveform_mutex_);
            waveform_cv_.wait(lock, [this]() { return waveform_stop_ || !waveform_queue_.empty(); });
            if (waveform_stop_) return;
            job = std::move(waveform_queue_.front());
            waveform_queue_.pop_front();
        }

        WaveformResult res = decode_waveform_sync(job.req);
        std::lock_guard lock(waveform_mutex_);
        complete_waveform_locked(job.req_id, std::move(res));
    }
}

void FmodAudioService::complete_waveform_locked(uint64_t req_id, WaveformResult result) {
    const auto pending = pending_waveforms_.find(req_id);
    if (pending == pending_waveforms_.end()) return;
    auto* disp = active_dispatcher();
    const uint64_t task_id = disp->post_completion(
        std::move(pending->second.completion_slot),
        [this, alive = alive_, req_id, result = std::move(result)]() {
            if (!alive->load(std::memory_order_acquire)) return;
            WaveformCallback callback;
            {
                std::lock_guard lock(waveform_mutex_);
                const auto ready = pending_waveforms_.find(req_id);
                if (ready == pending_waveforms_.end()) return;
                callback = std::move(ready->second.callback);
                pending_waveforms_.erase(ready);
            }
            callback(req_id, result);
        },
        dispatcher_owner_);
    if (task_id != 0) {
        pending->second.completion_task = task_id;
    } else {
        pending_waveforms_.erase(pending);
    }
}

std::string FmodAudioService::resolve_waveform_source_path(
    std::string_view song_id,
    int32_t difficulty,
    std::string_view explicit_path,
    const std::optional<std::string>& custom_audio_override,
    const HostPathResolverFn& vfs_resolver) {
    if (!explicit_path.empty()) {
        if (vfs_resolver) {
            if (auto resolved = vfs_resolver(explicit_path); resolved && !resolved->empty()) {
                return *resolved;
            }
        }
        return std::string(explicit_path);
    }
    if (!song_id.empty()) {
        if (custom_audio_override && !custom_audio_override->empty()) {
            return *custom_audio_override;
        }
        if (vfs_resolver) {
            const std::string base_dir = "songs/" + std::string(song_id) + "/";
            if (difficulty >= 0 && difficulty <= 4) {
                for (const char* ext : {".ogg", ".wav", ".mp3"}) {
                    if (auto p = vfs_resolver(base_dir + std::to_string(difficulty) + ext); p && !p->empty()) {
                        return *p;
                    }
                }
            }
            for (const char* name : {"base.ogg", "base.wav", "base.mp3"}) {
                if (auto p = vfs_resolver(base_dir + name); p && !p->empty()) {
                    return *p;
                }
            }
        }
    }
    return {};
}

uint64_t FmodAudioService::extract_waveform(std::string owner_mod_id,
                                            WaveformRequest req,
                                            WaveformCallback cb) {
    if (!cb || req.resolved_path.empty()) return 0;
    req.bins = std::clamp(req.bins, 16, 4096);
    const std::string key = build_waveform_cache_key(req);

    auto completion_slot = active_dispatcher()->reserve_completion();
    if (!completion_slot) return 0;
    auto cached = lookup_waveform_cache(key);
    uint64_t req_id = 0;
    {
        std::lock_guard lock(waveform_mutex_);
        req_id = next_waveform_req_id_++;
        pending_waveforms_.emplace(req_id, PendingWaveform{
            std::move(owner_mod_id), std::move(cb), std::move(completion_slot)});
        if (cached) {
            complete_waveform_locked(req_id, std::move(*cached));
            return req_id;
        }
        waveform_queue_.push_back(PendingWaveformJob{req_id, std::move(req)});
        ensure_waveform_worker_locked();
    }
    waveform_cv_.notify_one();
    return req_id;
}

bool FmodAudioService::register_bgm_source_override(std::string_view owner_mod_id,
                                                    std::string_view song_id, int32_t difficulty,
                                                    float rate, std::string_view host_audio_path) {
    const auto* dispatcher = dispatcher_.load(std::memory_order_acquire);
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE ||
        (dispatcher && !dispatcher->is_main_thread())) return false;
    if (!host_audio_path.empty()) {
        const std::filesystem::path path(host_audio_path);
        std::error_code ec;
        if (!load_bgm_hook_ || !play_bgm_hook_ || !gameplay_bgm_layout_verified_ ||
            !path.is_absolute() || !std::filesystem::is_regular_file(path, ec)) return false;
    }
    return set_bgm_source_override(owner_mod_id, song_id, difficulty, rate, host_audio_path);
}

bool FmodAudioService::set_bgm_source_override(std::string_view owner_mod_id,
                                               std::string_view song_id,
                                               int32_t difficulty,
                                               float rate,
                                               std::string_view host_audio_path) {
    const bool valid_id = !song_id.empty() && song_id.size() <= 128 &&
        song_id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string_view::npos;
    if (owner_mod_id.empty() || !valid_id || difficulty < -1 || difficulty > 4 ||
        !std::isfinite(rate) || rate < kMinPlaybackRate || rate > kMaxPlaybackRate) {
        return false;
    }
    const int32_t rate_millis = static_cast<int32_t>(std::lround(rate * 1000.0f));
    std::lock_guard lock(sfx_resolver_mutex_);
    bgm_overrides_.erase(
        std::remove_if(bgm_overrides_.begin(), bgm_overrides_.end(),
                       [&](const BgmSourceOverride& o) {
                           return o.owner_mod_id == owner_mod_id &&
                                  o.song_id == song_id &&
                                  o.difficulty == difficulty &&
                                  std::abs(o.rate_millis - rate_millis) <= 5;
                       }),
        bgm_overrides_.end());
    if (!host_audio_path.empty()) {
        bgm_overrides_.push_back(BgmSourceOverride{
            std::string(owner_mod_id),
            std::string(song_id),
            difficulty,
            rate_millis,
            std::string(host_audio_path),
        });
    }
    return true;
}

std::optional<std::string> FmodAudioService::find_bgm_source_override(std::string_view song_id,
                                                                      int32_t difficulty,
                                                                      float rate, float* matched_rate) const {
    if (song_id.empty() || !std::isfinite(rate)) return std::nullopt;
    const int32_t rate_millis = static_cast<int32_t>(std::lround(rate * 1000.0f));
    std::lock_guard lock(sfx_resolver_mutex_);
    // Prefer exact difficulty match over wildcard (-1) match.
    const BgmSourceOverride* fallback = nullptr;
    for (auto it = bgm_overrides_.rbegin(); it != bgm_overrides_.rend(); ++it) {
        if (it->song_id != song_id) continue;
        if (std::abs(it->rate_millis - rate_millis) > 5) continue;
        if (it->difficulty == difficulty) {
            fallback = &(*it);
            break;
        }
        if (it->difficulty < 0 && !fallback) fallback = &(*it);
    }
    if (fallback) {
        if (matched_rate) *matched_rate = static_cast<float>(fallback->rate_millis) / 1000.0f;
        return fallback->host_audio_path;
    }
    return std::nullopt;
}

std::string FmodAudioService::resolve_bgm_override_for_path(std::string_view raw_path, float* matched_rate) const {
    std::string song_id;
    int32_t diff = -1;
    if (!parse_song_id_and_diff_from_path(raw_path, song_id, diff)) return {};
    const auto filename = raw_path.substr(raw_path.find_last_of("/\\") + 1);
    if (filename != "base.ogg" &&
        (diff < 0 || filename.size() != 5 || !filename.ends_with(".ogg"))) return {};
    const float rate = desired_song_rate_.load(std::memory_order_acquire);
    if (auto ovr = find_bgm_source_override(song_id, diff, rate, matched_rate)) {
        return *ovr;
    }
    return {};
}

} // namespace ark::runtime
