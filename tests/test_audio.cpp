#include "support/test_assert.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_audio_fixtures.hpp"
#include "support/test_nodes.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include "ark/core/vfs.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_lua_host.hpp"
#include "ui_service/cocos_bridge.hpp"

namespace ark::tests {

// -----------------------------------------------------------------------------
// Test 13: FmodAudioService C API + ChannelGroup unwrap & rate/seek sync
// -----------------------------------------------------------------------------

void test_fmod_audio_service_channelgroup_unwrap() {
    MockFmodChannel ch{};
    MockFmodGroup grp{&ch};
    ark::core::VirtualFileSystem vfs;
    ark::runtime::FmodAudioService audio(nullptr, nullptr, &vfs);
    audio.bind_api_table(make_mock_fmod_api());
    ARK_CHECK(audio.ready());
    ARK_CHECK(audio.resolve_channel(&grp) == &ch);
    ARK_CHECK(audio.song_length_ms(&grp) == 142845);

    ARK_CHECK(audio.set_rate(&grp, 0.75f));
    ARK_CHECK(ch.freq > 35999.0f && ch.freq < 36001.0f); // 48000 * 0.75

    // Repeated forget_song() + set_rate() MUST NOT compound frequency (uses FMOD_Sound_GetDefaults)!
    audio.forget_song();
    ARK_CHECK(audio.set_rate(&grp, 1.3f));
    ARK_CHECK(ch.freq > 62399.0f && ch.freq < 62401.0f); // 48000 * 1.3
    audio.forget_song();
    ARK_CHECK(audio.set_rate(&grp, 1.3f));
    ARK_CHECK(ch.freq > 62399.0f && ch.freq < 62401.0f); // Still 62400, NEVER 81120!

    // Empty ChannelGroup (count == 0) must return nullptr instead of raw ChannelGroup* (prevents rc=30 spam).
    MockFmodGroup empty_grp{nullptr};
    ARK_CHECK(audio.resolve_channel(&empty_grp) == nullptr);
    ARK_CHECK(!audio.set_rate(&empty_grp, 1.2f));

    // Channel handle swap (e.g. FMOD song relaunch allocating a new Channel*) must
    // reset cached base_frequency_ / applied_rate_ and re-apply rate on the new handle.
    MockFmodChannel ch2{};
    ch2.default_freq = 44100.0f;
    ch2.freq = 44100.0f;
    grp.child = &ch2;
    ARK_CHECK(audio.resolve_channel(&grp) == &ch2);
    ARK_CHECK(audio.set_rate(&grp, 0.75f));
    ARK_CHECK(ch2.freq > 33074.0f && ch2.freq < 33076.0f); // 44100 * 0.75

    // Composable SFX path resolver pipeline (used for special ArcTap SFX redirection).
    const uint64_t r1 = audio.add_sfx_path_resolver("mod.sfx", [](std::string_view p) -> std::optional<std::string> {
        if (p == "file:///android_asset/songs/demo/glass.ogg") {
            return "/data/user/0/moe.zkd.arc/files/cb/active/songs/demo/glass.ogg";
        }
        return std::nullopt;
    });
    ARK_CHECK(r1 != 0);
    ARK_CHECK(audio.resolve_sfx_path("file:///android_asset/songs/demo/glass.ogg") ==
              "/data/user/0/moe.zkd.arc/files/cb/active/songs/demo/glass.ogg");
    ARK_CHECK(audio.resolve_sfx_path("file:///android_asset/songs/demo/missing.ogg") ==
              "file:///android_asset/songs/demo/missing.ogg");
    ARK_CHECK(audio.unregister_mod("mod.sfx") == 1);
    ARK_CHECK(audio.resolve_sfx_path("file:///android_asset/songs/demo/glass.ogg") ==
              "file:///android_asset/songs/demo/glass.ogg");
    ARK_CHECK(vfs.mount_file("test.base_vfs", 1, "audio/shutter_open.wav", "/external/audio/shutter_open.wav"));
    ARK_CHECK(audio.resolve_sfx_path("file:///android_asset/audio/shutter_open.wav") == "/external/audio/shutter_open.wav");
    ARK_CHECK(audio.resolve_sfx_path("/audio/shutter_open.wav") == "/audio/shutter_open.wav");

    // Song-audio path classifier must never speed-mod menu/title BGM
    ARK_CHECK(ark::runtime::FmodAudioService::is_song_audio_path("songs/cryogenic/base.ogg"));
    ARK_CHECK(ark::runtime::FmodAudioService::is_song_audio_path("/data/user/0/moe.zkd.arc/files/songs/mulimuli/base.ogg"));
    ARK_CHECK(!ark::runtime::FmodAudioService::is_song_audio_path("audio/bgm_menu.ogg"));
    ARK_CHECK(!ark::runtime::FmodAudioService::is_song_audio_path("songs/cryogenic/preview.ogg"));
    ARK_CHECK(!ark::runtime::FmodAudioService::is_song_audio_path(""));

    ARK_CHECK(audio.seek_ms(&grp, 24500));
    ARK_CHECK(audio.position_ms(&grp) == 24500);
    ARK_CHECK(audio.set_paused(&grp, true));
    ARK_CHECK(ch2.paused == 1);
    ARK_CHECK(audio.is_playing(&grp));
}

// -----------------------------------------------------------------------------
// Test 35 (M1.2): AudioProviderFMODAndroid bindings & Lua ark.audio.* SDK
// -----------------------------------------------------------------------------
struct MockAudioProviderState {
    std::string last_bgm;
    int last_channel = -1;
    bool bgm_playing = false;
    bool bgm_paused = false;
    float bgm_vol = 1.0f;
    int bgm_pos_ms = 0;
    std::string last_sfx;
    float last_sfx_vol = 0.0f;
    int stop_sfx_calls = 0;
    int preload_sfx_calls = 0;
    int unload_bgm_calls = 0;
};
static MockAudioProviderState g_mock_ap{};

static void mock_ap_load_bgm(void*, const char* p, int ch) { g_mock_ap.last_bgm = p ? p : ""; g_mock_ap.last_channel = ch; }
static void mock_ap_play_bgm(void*, bool, int start_ms, int ch) { g_mock_ap.bgm_playing = true; g_mock_ap.bgm_pos_ms = start_ms; g_mock_ap.last_channel = ch; }
static void mock_ap_unload_bgm(void*, int) { g_mock_ap.bgm_playing = false; ++g_mock_ap.unload_bgm_calls; }
static void mock_ap_set_paused(void*, bool p, int) { g_mock_ap.bgm_paused = p; }
static void mock_ap_set_vol(void*, float v, int) { g_mock_ap.bgm_vol = v; }
static int  mock_ap_get_pos(void*, int) { return g_mock_ap.bgm_pos_ms; }
static void mock_ap_set_pos(void*, int ms, int) { g_mock_ap.bgm_pos_ms = ms; }
static void mock_ap_play_sfx(void*, const char* p, bool, bool, float v, int, int) { g_mock_ap.last_sfx = p ? p : ""; g_mock_ap.last_sfx_vol = v; }
static void mock_ap_stop_sfx(void*, const char*) { ++g_mock_ap.stop_sfx_calls; }
static void mock_ap_preload_sfx(void*, const char*) { ++g_mock_ap.preload_sfx_calls; }
static void mock_ap_set_sfx_vol(void*, const char*, float v) { g_mock_ap.last_sfx_vol = v; }

void test_audio_provider_and_lua_audio_sdk() {
    using namespace ark::core;
    using namespace ark::runtime;

    g_mock_ap = MockAudioProviderState{};
    FmodAudioService audio;
    AudioProviderApiTable pt{};
    pt.load_bgm = &mock_ap_load_bgm;
    pt.play_bgm = &mock_ap_play_bgm;
    pt.unload_bgm = &mock_ap_unload_bgm;
    pt.set_bgm_paused = &mock_ap_set_paused;
    pt.set_bgm_volume = &mock_ap_set_vol;
    pt.get_bgm_position = &mock_ap_get_pos;
    pt.set_bgm_position = &mock_ap_set_pos;
    pt.play_sfx = &mock_ap_play_sfx;
    pt.stop_sfx = &mock_ap_stop_sfx;
    pt.preload_sfx = &mock_ap_preload_sfx;
    pt.set_sfx_volume = &mock_ap_set_sfx_vol;
    audio.bind_provider_table(pt);

    std::vector<uint8_t> fake_provider(0x40, 0);
    audio.set_provider_override(fake_provider.data());
    ARK_CHECK(audio.provider_ready());

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    CocosBridge bridge(std::move(ops));
    GameplayContext gameplay(&bridge, nullptr);

    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.audio = &audio;
    sb.gameplay = &gameplay;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_STANDARD;
    ark::tests::TestLuaHost lua(std::move(sb));

    // 1. In menus (GameScene inactive): preview BGM & custom SFX work even in STANDARD mode!
    std::string err;
    ARK_CHECK(lua.execute_script("demo.audio_mod", 50, R"(
        assert(ark.audio.is_ready())
        assert(ark.audio.play_sfx(13))
        assert(ark.audio.preload_sfx_file("audio/custom_tap.wav"))
        assert(ark.audio.play_sfx_file("audio/custom_tap.wav", false, 0.75))
        assert(ark.audio.set_sfx_volume("audio/custom_tap.wav", 0.5))
        assert(ark.audio.stop_sfx_file("audio/custom_tap.wav"))
        assert(ark.audio.load_bgm("songs/demo/preview.ogg", 0))
        assert(ark.audio.play_bgm(true, 15000, 0))
        assert(ark.audio.set_bgm_volume(0.8, 0))
        assert(ark.audio.get_bgm_position(0) == 15000)
        assert(ark.audio.set_bgm_position(22000, 0))
        assert(ark.audio.get_bgm_position(0) == 22000)
    )", &err));

    ARK_CHECK(!ops_raw->played_sfx_ids.empty() && ops_raw->played_sfx_ids.back() == 13);
    ARK_CHECK(g_mock_ap.last_bgm == "songs/demo/preview.ogg");
    ARK_CHECK(g_mock_ap.bgm_pos_ms == 22000);
    ARK_CHECK(g_mock_ap.last_sfx == "audio/custom_tap.wav");
    ARK_CHECK(g_mock_ap.preload_sfx_calls == 1 && g_mock_ap.stop_sfx_calls == 1);

    // 2. While GameScene is active in STANDARD mode: seeking/pausing BGM MUST be blocked!
    std::vector<uint8_t> fake_gs(0x500, 0);
    gameplay.attach_game_scene(fake_gs.data(), "official_song");
    ARK_CHECK(lua.execute_script("demo.audio_mod", 50, R"(
        assert(ark.audio.set_bgm_position(0, 0) == false)
        assert(ark.audio.set_bgm_paused(true, 0) == false)
        local guarded, value = pcall(ark.audio.load_bgm, {})
        assert(guarded and value == false)
        assert(ark.audio.set_bgm_volume(0.6, 0) == true)
    )", &err));

    // 3. In OFFLINE sandbox mode: seeking/pausing BGM during gameplay is allowed!
    lua.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(lua.execute_script("demo.audio_mod", 50, R"(
        assert(not pcall(ark.audio.load_bgm, {}))
        assert(ark.audio.set_bgm_position(5000, 0) == true)
        assert(ark.audio.set_bgm_paused(true, 0) == true)
        assert(ark.audio.get_bgm_position(0) == 5000)
    )", &err));
    ARK_CHECK(g_mock_ap.bgm_paused == true && g_mock_ap.bgm_pos_ms == 5000);
    gameplay.detach_game_scene(fake_gs.data());

    // 4. Null-sound guard: with verified provider layout, unloading an empty BGM slot
    //    must no-op instead of invoking AudioProviderFMOD::unloadBGM on nullptr (Bug #1).
    {
        FmodAudioService guarded_audio;
        guarded_audio.bind_provider_table(pt, /*gameplay_bgm_layout_verified=*/true);
        const auto& defaults = ark::bindings::ResolvedBindings::baseline();
        const size_t rec_sz = defaults.audio.fmod_channel_record_size;
        const size_t vec_off = defaults.audio.fmod_channel_vector_offset;
        std::vector<uint8_t> slots_buf(rec_sz * 2, 0);
        void* fake_sound = reinterpret_cast<void*>(static_cast<uintptr_t>(0x12340000));
        std::memcpy(slots_buf.data(), &fake_sound, sizeof(fake_sound));
        std::vector<uint8_t> verified_prov(vec_off + sizeof(void*) * 2 + 16, 0);
        uint8_t* begin_ptr = slots_buf.data();
        uint8_t* end_ptr = slots_buf.data() + slots_buf.size();
        std::memcpy(verified_prov.data() + vec_off, &begin_ptr, sizeof(begin_ptr));
        std::memcpy(verified_prov.data() + vec_off + sizeof(void*), &end_ptr, sizeof(end_ptr));
        guarded_audio.set_provider_override(verified_prov.data());

        g_mock_ap.unload_bgm_calls = 0;
        ARK_CHECK(guarded_audio.unload_bgm(0));
        ARK_CHECK(g_mock_ap.unload_bgm_calls == 1);

        // Simulate AudioProvider clearing bgmSlots_[0].sound = nullptr after first unload:
        void* null_sound = nullptr;
        std::memcpy(slots_buf.data(), &null_sound, sizeof(null_sound));
        ARK_CHECK(guarded_audio.unload_bgm(0));
        ARK_CHECK(g_mock_ap.unload_bgm_calls == 1); // Second unload MUST be suppressed!
        ARK_CHECK(guarded_audio.unload_bgm(1));
        ARK_CHECK(g_mock_ap.unload_bgm_calls == 1); // Slot 1 was already null -> suppressed!
    }

    // 5. Exception safety: native AudioProviderFMOD throws std::exception on FMOD_ERR_INVALID_HANDLE (30).
    //    FmodAudioService must catch all provider exceptions instead of terminating with SIGABRT.
    {
        AudioProviderApiTable throwing_pt{};
        throwing_pt.load_bgm = [](void*, const char*, int) { throw std::runtime_error("FMOD error 30"); };
        throwing_pt.play_bgm = [](void*, bool, int, int) { throw std::runtime_error("FMOD error 30"); };
        throwing_pt.unload_bgm = [](void*, int) { throw std::runtime_error("FMOD error 30"); };
        throwing_pt.set_bgm_paused = [](void*, bool, int) { throw std::runtime_error("FMOD error 30"); };
        throwing_pt.set_bgm_volume = [](void*, float, int) { throw std::runtime_error("FMOD error 30"); };
        throwing_pt.get_bgm_position = [](void*, int) -> int { throw std::runtime_error("FMOD error 30"); };
        throwing_pt.set_bgm_position = [](void*, int, int) { throw std::runtime_error("FMOD error 30"); };

        FmodAudioService safe_audio;
        safe_audio.bind_provider_table(throwing_pt, /*gameplay_bgm_layout_verified=*/false);
        int dummy_prov = 1;
        safe_audio.set_provider_override(&dummy_prov);
        ARK_CHECK(!safe_audio.load_bgm("file:///android_asset/songs/x/preview.ogg", 0));
        ARK_CHECK(!safe_audio.play_bgm(true, 0, 0));
        ARK_CHECK(!safe_audio.unload_bgm(0));
        ARK_CHECK(!safe_audio.set_bgm_paused(true, 1));
        ARK_CHECK(!safe_audio.set_bgm_volume(0.0f, 1));
        ARK_CHECK(safe_audio.get_bgm_position(0) == 0);
        ARK_CHECK(!safe_audio.set_bgm_position(1000, 0));
    }

    // 6. Exclusive BGM control & native BGM suppression lifecycle
    {
        FmodAudioService ctrl_audio;
        int dummy_prov = 1;
        ctrl_audio.bind_provider_table(pt, /*gameplay_bgm_layout_verified=*/false);
        ctrl_audio.set_provider_override(&dummy_prov);

        ARK_CHECK(!ctrl_audio.is_native_bgm_blocked());
        ARK_CHECK(ctrl_audio.acquire_bgm_control("ark.chart_studio"));
        ARK_CHECK(ctrl_audio.is_native_bgm_blocked());
        ARK_CHECK(ctrl_audio.bgm_control_owner() == "ark.chart_studio");
        ARK_CHECK(!ctrl_audio.release_bgm_control("other.mod"));
        ARK_CHECK(ctrl_audio.is_native_bgm_blocked());
        ARK_CHECK(ctrl_audio.unregister_mod("ark.chart_studio") >= 1u);
        ARK_CHECK(!ctrl_audio.is_native_bgm_blocked());

        ctrl_audio.set_native_bgm_suppressed(true);
        ARK_CHECK(ctrl_audio.is_native_bgm_blocked());
        ctrl_audio.set_native_bgm_suppressed(false);
        ARK_CHECK(!ctrl_audio.is_native_bgm_blocked());
    }
}

static void* mock_ap_preload_sfx_internal(void*, const char* p) {
    g_mock_ap.last_sfx = p ? p : "";
    ++g_mock_ap.preload_sfx_calls;
    return nullptr;
}

void test_safe_mode_essential_audio_redirect_hooks() {
    using namespace ark::core;
    using namespace ark::runtime;

    class RecordingInlineBackend final : public IHookBackend {
    public:
        bool supports_strategy(HookStrategy s) const noexcept override {
            return s == HookStrategy::InlineCode || s == HookStrategy::VTableSlot;
        }
        ark::core::HookHandle hook_vtable_slot(void**, void*) override { return {}; }
        ark::core::HookHandle hook_inline(void* target, void* detour) override {
            hooked_targets.emplace_back(target, detour);
            ark::core::HookHandle h{};
            h.id = next_id++;
            h.strategy = HookStrategy::InlineCode;
            h.original_fn = target;
            return h;
        }
        bool unhook(const ark::core::HookHandle&) override { return true; }
        std::vector<std::pair<void*, void*>> hooked_targets;
        uint64_t next_id = 1;
    };

    RecordingInlineBackend backend;
    NativeHookRegistry registry(nullptr, &backend, nullptr);
    VirtualFileSystem vfs;
    ARK_CHECK(vfs.mount_file("test.base_vfs", -1000, "audio/bgm_title.ogg", "/external/audio/bgm_title.ogg"));
    ARK_CHECK(vfs.mount_file("test.base_vfs", -1000, "audio/shutter_open.wav", "/external/audio/shutter_open.wav"));

    FmodAudioService audio(nullptr, nullptr, &vfs);
    AudioProviderApiTable pt{};
    pt.load_bgm = &mock_ap_load_bgm;
    pt.play_bgm = &mock_ap_play_bgm;
    pt.unload_bgm = &mock_ap_unload_bgm;
    pt.preload_sfx_internal = &mock_ap_preload_sfx_internal;
    audio.bind_provider_table(pt, /*gameplay_bgm_layout_verified=*/true);

    // Safe Mode without essential VFS redirect enabled: neither full nor essential audio hooks install.
    registry.set_inline_hooking_enabled(false);
    registry.set_safe_mode_essential_inline_hooking_enabled(false);
    ARK_CHECK(!audio.install_provider_hooks(registry));
    ARK_CHECK(!audio.install_essential_vfs_redirect_hooks(registry));
    ARK_CHECK(backend.hooked_targets.empty());

    // Safe Mode WITH essential VFS redirect enabled: ordinary inline hooks remain blocked, while ONLY
    // loadBGM + preloadSFXInternal VFS redirect hooks install and redirect android_asset paths.
    registry.set_safe_mode_essential_inline_hooking_enabled(true);
    ArkHookResult blocked{};
    ARK_CHECK(!registry.hook_inline_verified("user.mod", reinterpret_cast<uintptr_t>(&mock_ap_play_bgm),
                                             false, nullptr, reinterpret_cast<void*>(&mock_ap_play_bgm),
                                             10, &blocked));
    ARK_CHECK(!audio.install_provider_hooks(registry));
    ARK_CHECK(audio.install_essential_vfs_redirect_hooks(registry));
    ARK_CHECK(backend.hooked_targets.size() == 2u);
    ARK_CHECK(backend.hooked_targets[0].first == reinterpret_cast<void*>(&mock_ap_load_bgm));
    ARK_CHECK(backend.hooked_targets[1].first == reinterpret_cast<void*>(&mock_ap_preload_sfx_internal));

    g_mock_ap = MockAudioProviderState{};
    auto load_detour = reinterpret_cast<void (*)(void*, const char*, int)>(backend.hooked_targets[0].second);
    auto sfx_detour = reinterpret_cast<void* (*)(void*, const char*)>(backend.hooked_targets[1].second);
    load_detour(nullptr, "file:///android_asset/audio/bgm_title.ogg", 0);
    ARK_CHECK(g_mock_ap.last_bgm == "/external/audio/bgm_title.ogg");
    (void)sfx_detour(nullptr, "file:///android_asset/audio/shutter_open.wav");
    ARK_CHECK(g_mock_ap.last_sfx == "/external/audio/shutter_open.wav");

    audio.uninstall_provider_hooks();
}

namespace {

struct StaticIosAudioState {
    volatile int stub_tag = 0;
    MockFmodChannel bgm_ch{};
    MockFmodChannel sfx_ch{};
    void* bgm_sound = reinterpret_cast<void*>(static_cast<uintptr_t>(0x4100));
    void* sfx_sound = reinterpret_cast<void*>(static_cast<uintptr_t>(0x4200));
    void* fmod_sys = reinterpret_cast<void*>(static_cast<uintptr_t>(0x4300));
    void* group = reinterpret_cast<void*>(static_cast<uintptr_t>(0x4400));
    int play_bgm_calls = 0;
    bool last_loop = false;
    int last_arg2_channel = -1;
    int last_arg3_delay = -1;
    int get_delay_calls = 0;
    int set_delay_calls = 0;
    uint64_t last_set_delay_start = 0;
    bool last_set_delay_stop = false;
    size_t sched_vec_off = 32;
    size_t sched_rec_sz = 40;
    size_t sched_snd_off = 24;
    size_t sched_ch_off = 32;
    std::vector<uint8_t> provider_buf;
    std::vector<uint8_t> bgm_slots_buf;
    std::vector<uint8_t> scheduled_voices_buf;
};
static StaticIosAudioState* g_static_ios = nullptr;

int st_ch_set_freq(void* c, float hz) {
    g_static_ios->stub_tag = 1;
    if (c == &g_static_ios->bgm_ch) g_static_ios->bgm_ch.freq = hz;
    else if (c == &g_static_ios->sfx_ch) g_static_ios->sfx_ch.freq = hz;
    return 0;
}
int st_ch_get_freq(void* c, float* hz) {
    g_static_ios->stub_tag = 2;
    *hz = (c == &g_static_ios->sfx_ch) ? g_static_ios->sfx_ch.freq : g_static_ios->bgm_ch.freq;
    return 0;
}
int st_ch_set_pos(void* c, uint32_t p, uint32_t) {
    g_static_ios->stub_tag = 3;
    if (c == &g_static_ios->bgm_ch) g_static_ios->bgm_ch.pos_ms = p;
    return 0;
}
int st_ch_get_pos(void* c, uint32_t* p, uint32_t) {
    g_static_ios->stub_tag = 4;
    *p = (c == &g_static_ios->bgm_ch) ? g_static_ios->bgm_ch.pos_ms : 0u;
    return 0;
}
int st_cc_set_paused(void* c, bool p) {
    g_static_ios->stub_tag = 5;
    if (c == &g_static_ios->bgm_ch) g_static_ios->bgm_ch.paused = p ? 1 : 0;
    return 0;
}
int st_cc_get_paused(void* c, bool* p) {
    g_static_ios->stub_tag = 6;
    *p = (c == &g_static_ios->bgm_ch) ? (g_static_ios->bgm_ch.paused != 0) : false;
    return 0;
}
int st_cc_is_playing(void* c, bool* pl) {
    g_static_ios->stub_tag = 7;
    *pl = (c == &g_static_ios->bgm_ch) ? (g_static_ios->bgm_ch.playing != 0) : false;
    return 0;
}
int st_ch_get_sound(void* c, void** s) {
    g_static_ios->stub_tag = 8;
    if (c == &g_static_ios->bgm_ch) { *s = g_static_ios->bgm_sound; return 0; }
    if (c == &g_static_ios->sfx_ch) { *s = g_static_ios->sfx_sound; return 0; }
    return 30;
}
int st_snd_get_len(void* s, uint32_t* len, uint32_t) {
    g_static_ios->stub_tag = 9;
    if (s == g_static_ios->bgm_sound) { *len = g_static_ios->bgm_ch.length_ms; return 0; }
    return 30;
}
int st_snd_get_defaults(void* s, float* freq, int* prio) {
    g_static_ios->stub_tag = 10;
    if (freq) *freq = (s == g_static_ios->sfx_sound) ? 44100.0f : g_static_ios->bgm_ch.default_freq;
    if (prio) *prio = 128;
    return 0;
}
int st_snd_get_name(void*, char* out, int cap) {
    g_static_ios->stub_tag = 11;
    if (out && cap > 0) out[0] = '\0';
    return 0;
}
int st_grp_get_num(void* g, int* c) {
    g_static_ios->stub_tag = 12;
    if (g != g_static_ios->group) return 30;
    *c = 1;
    return 0;
}
int st_grp_get_ch(void* g, int idx, void** out) {
    g_static_ios->stub_tag = 13;
    if (g != g_static_ios->group || idx != 0) return 30;
    *out = &g_static_ios->bgm_ch;
    return 0;
}
int st_cc_get_sys(void*, void** sys) { g_static_ios->stub_tag = 14; *sys = g_static_ios->fmod_sys; return 0; }
int st_sys_create_dsp(void*, int, void** dsp) { g_static_ios->stub_tag = 15; *dsp = reinterpret_cast<void*>(0x5500); return 0; }
int st_dsp_set_param(void*, int, float) { g_static_ios->stub_tag = 16; return 0; }
int st_cc_add_dsp(void*, int, void*) { g_static_ios->stub_tag = 17; return 0; }
int st_cc_remove_dsp(void*, void*) { g_static_ios->stub_tag = 18; return 0; }
int st_dsp_release(void*) { g_static_ios->stub_tag = 19; return 0; }
int st_sys_create_sound(void*, const char*, uint32_t, void*, void**) { g_static_ios->stub_tag = 20; return 1; }
int st_snd_get_format(void*, int*, int*, int*, int*) { g_static_ios->stub_tag = 21; return 1; }
int st_snd_read_data(void*, void*, uint32_t, uint32_t*) { g_static_ios->stub_tag = 22; return 1; }
int st_snd_release(void*) { g_static_ios->stub_tag = 23; return 0; }
int st_sys_get_sw_fmt(void*, int* rate, int* mode, int* speakers) {
    g_static_ios->stub_tag = 24;
    if (rate) *rate = 48000;
    if (mode) *mode = 3;
    if (speakers) *speakers = 2;
    return 0;
}
int st_cc_get_dsp_clock(void*, uint64_t* local, uint64_t* parent) {
    g_static_ios->stub_tag = 25;
    if (local) *local = 10000;
    if (parent) *parent = 20000;
    return 0;
}
int st_cc_get_delay(void*, uint64_t* start, uint64_t* end, bool* stop) {
    g_static_ios->stub_tag = 26;
    ++g_static_ios->get_delay_calls;
    if (start) *start = 68000;
    if (end) *end = 0;
    if (stop) *stop = true;
    return 0;
}
int st_cc_set_delay(void*, uint64_t start, uint64_t, bool stop) {
    g_static_ios->stub_tag = 27;
    ++g_static_ios->set_delay_calls;
    g_static_ios->last_set_delay_start = start;
    g_static_ios->last_set_delay_stop = stop;
    return 0;
}
int st_cc_stop(void*) { g_static_ios->stub_tag = 28; return 0; }

void st_ap_load_bgm(void* provider, const char*, int slot) {
    g_static_ios->stub_tag = 29;
    // A new primary sound starts with no scheduled voices in the provider.
    if (slot == 0) {
        std::memset(static_cast<uint8_t*>(provider) + g_static_ios->sched_vec_off, 0, 2 * sizeof(void*));
    }
}
void st_ap_play_bgm(void*, bool loop, int channel, int delay_ms) {
    g_static_ios->stub_tag = 30;
    ++g_static_ios->play_bgm_calls;
    g_static_ios->last_loop = loop;
    g_static_ios->last_arg2_channel = channel;
    g_static_ios->last_arg3_delay = delay_ms;
}
void st_ap_unload_bgm(void*, int) { g_static_ios->stub_tag = 31; }
void st_ap_set_paused(void*, bool, int) { g_static_ios->stub_tag = 32; }
void st_ap_set_vol(void*, float, int) { g_static_ios->stub_tag = 33; }
int st_ap_get_pos(void*, int) { g_static_ios->stub_tag = 34; return static_cast<int>(g_static_ios->bgm_ch.pos_ms); }
void st_ap_set_pos(void*, int ms, int) { g_static_ios->stub_tag = 35; g_static_ios->bgm_ch.pos_ms = static_cast<uint32_t>(std::max(0, ms)); }
void st_ap_play_sfx(void*, const char*, bool, bool, float, int, int) { g_static_ios->stub_tag = 36; }
void st_ap_stop_sfx(void*, const char*) { g_static_ios->stub_tag = 37; }
void st_ap_preload_sfx(void*, const char*) { g_static_ios->stub_tag = 38; }
void st_ap_set_sfx_vol(void*, const char*, float) { g_static_ios->stub_tag = 39; }
void* st_ap_preload_sfx_internal(void*, const char*) { g_static_ios->stub_tag = 40; return nullptr; }
void st_ap_schedule_sfx(void* provider, const void*) {
    g_static_ios->stub_tag = 41;
    g_static_ios->scheduled_voices_buf.assign(g_static_ios->sched_rec_sz, 0);
    std::memcpy(g_static_ios->scheduled_voices_buf.data() + g_static_ios->sched_snd_off,
                &g_static_ios->sfx_sound, sizeof(void*));
    void* sfx_ch_ptr = &g_static_ios->sfx_ch;
    std::memcpy(g_static_ios->scheduled_voices_buf.data() + g_static_ios->sched_ch_off,
                &sfx_ch_ptr, sizeof(void*));
    uint8_t* begin = g_static_ios->scheduled_voices_buf.data();
    uint8_t* end = begin + g_static_ios->scheduled_voices_buf.size();
    auto* prov_bytes = static_cast<uint8_t*>(provider);
    std::memcpy(prov_bytes + g_static_ios->sched_vec_off, &begin, sizeof(begin));
    std::memcpy(prov_bytes + g_static_ios->sched_vec_off + sizeof(void*), &end, sizeof(end));
}

} // namespace

void test_static_ios_audio_bindings_and_hooks() {
    using namespace ark::core;
    using namespace ark::runtime;
    using namespace ark::bindings;

    StaticIosAudioState state{};
    g_static_ios = &state;
    const auto& abi = ResolvedBindings::baseline().audio;
    state.bgm_slots_buf.assign(abi.fmod_channel_record_size, 0);
    std::memcpy(state.bgm_slots_buf.data(), &state.bgm_sound, sizeof(void*));
    void* bgm_ch_ptr = &state.bgm_ch;
    std::memcpy(state.bgm_slots_buf.data() + abi.fmod_channel_in_record_offset, &bgm_ch_ptr, sizeof(void*));
    state.provider_buf.assign(0x100, 0);
    std::memcpy(state.provider_buf.data() + abi.audio_provider_channel_group_offset, &state.group, sizeof(void*));
    uint8_t* slots_begin = state.bgm_slots_buf.data();
    uint8_t* slots_end = slots_begin + state.bgm_slots_buf.size();
    std::memcpy(state.provider_buf.data() + abi.fmod_channel_vector_offset, &slots_begin, sizeof(slots_begin));
    std::memcpy(state.provider_buf.data() + abi.fmod_channel_vector_offset + sizeof(void*), &slots_end, sizeof(slots_end));

    std::vector<std::pair<std::string, uintptr_t>> fns = {
        {"FMOD::Channel::setFrequency", reinterpret_cast<uintptr_t>(&st_ch_set_freq)},
        {"FMOD::Channel::getFrequency", reinterpret_cast<uintptr_t>(&st_ch_get_freq)},
        {"FMOD::Channel::setPosition", reinterpret_cast<uintptr_t>(&st_ch_set_pos)},
        {"FMOD::Channel::getPosition", reinterpret_cast<uintptr_t>(&st_ch_get_pos)},
        {"FMOD::ChannelControl::setPaused", reinterpret_cast<uintptr_t>(&st_cc_set_paused)},
        {"FMOD::ChannelControl::getPaused", reinterpret_cast<uintptr_t>(&st_cc_get_paused)},
        {"FMOD::ChannelControl::isPlaying", reinterpret_cast<uintptr_t>(&st_cc_is_playing)},
        {"FMOD::Channel::getCurrentSound", reinterpret_cast<uintptr_t>(&st_ch_get_sound)},
        {"FMOD::Sound::getLength", reinterpret_cast<uintptr_t>(&st_snd_get_len)},
        {"FMOD::Sound::getDefaults", reinterpret_cast<uintptr_t>(&st_snd_get_defaults)},
        {"FMOD::Sound::getName", reinterpret_cast<uintptr_t>(&st_snd_get_name)},
        {"FMOD::ChannelGroup::getNumChannels", reinterpret_cast<uintptr_t>(&st_grp_get_num)},
        {"FMOD::ChannelGroup::getChannel", reinterpret_cast<uintptr_t>(&st_grp_get_ch)},
        {"FMOD::ChannelControl::getSystemObject", reinterpret_cast<uintptr_t>(&st_cc_get_sys)},
        {"FMOD::System::createDSPByType", reinterpret_cast<uintptr_t>(&st_sys_create_dsp)},
        {"FMOD::DSP::setParameterFloat", reinterpret_cast<uintptr_t>(&st_dsp_set_param)},
        {"FMOD::ChannelControl::addDSP", reinterpret_cast<uintptr_t>(&st_cc_add_dsp)},
        {"FMOD::ChannelControl::removeDSP", reinterpret_cast<uintptr_t>(&st_cc_remove_dsp)},
        {"FMOD::DSP::release", reinterpret_cast<uintptr_t>(&st_dsp_release)},
        {"FMOD::System::createSound", reinterpret_cast<uintptr_t>(&st_sys_create_sound)},
        {"FMOD::Sound::getFormat", reinterpret_cast<uintptr_t>(&st_snd_get_format)},
        {"FMOD::Sound::readData", reinterpret_cast<uintptr_t>(&st_snd_read_data)},
        {"FMOD::Sound::release", reinterpret_cast<uintptr_t>(&st_snd_release)},
        {"FMOD::System::getSoftwareFormat", reinterpret_cast<uintptr_t>(&st_sys_get_sw_fmt)},
        {"FMOD::ChannelControl::getDSPClock", reinterpret_cast<uintptr_t>(&st_cc_get_dsp_clock)},
        {"FMOD::ChannelControl::getDelay", reinterpret_cast<uintptr_t>(&st_cc_get_delay)},
        {"FMOD::ChannelControl::setDelay", reinterpret_cast<uintptr_t>(&st_cc_set_delay)},
        {"FMOD::ChannelControl::stop", reinterpret_cast<uintptr_t>(&st_cc_stop)},
        {"AudioProvider::loadBGM", reinterpret_cast<uintptr_t>(&st_ap_load_bgm)},
        {"AudioProvider::playBGM", reinterpret_cast<uintptr_t>(&st_ap_play_bgm)},
        {"AudioProvider::unloadBGM", reinterpret_cast<uintptr_t>(&st_ap_unload_bgm)},
        {"AudioProvider::setBGMPaused", reinterpret_cast<uintptr_t>(&st_ap_set_paused)},
        {"AudioProvider::setBGMVolume", reinterpret_cast<uintptr_t>(&st_ap_set_vol)},
        {"AudioProvider::getBGMPosition", reinterpret_cast<uintptr_t>(&st_ap_get_pos)},
        {"AudioProvider::setBGMPosition", reinterpret_cast<uintptr_t>(&st_ap_set_pos)},
        {"AudioProvider::playSFX", reinterpret_cast<uintptr_t>(&st_ap_play_sfx)},
        {"AudioProvider::stopSFX", reinterpret_cast<uintptr_t>(&st_ap_stop_sfx)},
        {"AudioProvider::preloadSFX", reinterpret_cast<uintptr_t>(&st_ap_preload_sfx)},
        {"AudioProvider::setSFXVolume", reinterpret_cast<uintptr_t>(&st_ap_set_sfx_vol)},
        {"AudioProvider::preloadSFXInternal", reinterpret_cast<uintptr_t>(&st_ap_preload_sfx_internal)},
        {"AudioProvider::scheduleSFX", reinterpret_cast<uintptr_t>(&st_ap_schedule_sfx)},
    };
    uintptr_t min_addr = fns.front().second;
    uintptr_t max_addr = fns.front().second;
    for (const auto& [_, addr] : fns) {
        min_addr = std::min(min_addr, addr);
        max_addr = std::max(max_addr, addr);
    }
    const uintptr_t base = min_addr - 0x100u;

    auto profile = std::make_shared<BindingProfile>(*BindingProfileLoader::baseline_profile());
    profile->platform = "ios-arm64";
    profile->build_id = "e0598f23b9ad36739b2f86feeeea682a";
    for (const auto& [name, addr] : fns) {
        BindingSymbolEntry entry{};
        entry.rva = addr - base;
        std::memcpy(entry.expected_bytes.data(), reinterpret_cast<const void*>(addr), 16);
        profile->symbols[name] = std::move(entry);
    }

    class StaticAudioImage final : public IBinaryImage {
    public:
        StaticAudioImage(uintptr_t b, uintptr_t end_a, std::shared_ptr<BindingProfile> p)
            : base_(b), end_(end_a) { set_binding_profile(std::move(p)); }
        std::string image_name() const override { return "Arc-mobile"; }
        std::string build_id() const override { return "e0598f23b9ad36739b2f86feeeea682a"; }
        uintptr_t base_address() const override { return base_; }
        bool supports_native_game_abi() const noexcept override { return true; }
        std::optional<SectionView> text_section() const override {
            return SectionView{"__text", base_, reinterpret_cast<const uint8_t*>(base_), (end_ - base_) + 64u};
        }
        std::optional<SectionView> rodata_section() const override { return std::nullopt; }
        std::optional<SectionView> relro_section() const override { return std::nullopt; }
        std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }
        void* find_exported_symbol(std::string_view) const override { return nullptr; }
    private:
        uintptr_t base_;
        uintptr_t end_;
    } image(base, max_addr, profile);

    class RecordingBackend final : public IHookBackend {
    public:
        bool supports_strategy(HookStrategy s) const noexcept override { return s == HookStrategy::InlineCode; }
        ark::core::HookHandle hook_vtable_slot(void**, void*) override { return {}; }
        ark::core::HookHandle hook_inline(void* target, void* detour) override {
            hooks[target] = detour;
            return ark::core::HookHandle{next_id++, HookStrategy::InlineCode, target};
        }
        bool unhook(const ark::core::HookHandle&) override { return true; }
        std::unordered_map<void*, void*> hooks;
        uint64_t next_id = 1;
    } backend;

    MainThreadDispatcher main_thread;
    main_thread.bind_current_thread_as_main();
    NativeHookRegistry registry(&image, &backend);
    FmodAudioService audio(nullptr, &main_thread);
    ARK_CHECK(audio.bind_game_image(image));
    ARK_CHECK(audio.ready());
    ARK_CHECK(audio.provider_ready());
    audio.set_provider_override(state.provider_buf.data());
    audio.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(audio.resolve_active_channel_group() == state.group);
    ARK_CHECK(audio.active_bgm_length_ms() == 142845);

    ARK_CHECK(audio.install_provider_hooks(registry));
    ARK_CHECK(audio.provider_hooks_installed());
    ARK_CHECK(audio.sfx_hook_installed());
    ARK_CHECK(audio.scheduled_sfx_hook_installed());
    ARK_CHECK(backend.hooks.size() == 5u);

    // Native iOS playBGM argument order is (self, loop, channel, delay_ms).
    ARK_CHECK(audio.play_bgm(true, 250, 0));
    ARK_CHECK(state.play_bgm_calls == 1);
    ARK_CHECK(state.last_loop == true);
    ARK_CHECK(state.last_arg2_channel == 0);
    ARK_CHECK(state.last_arg3_delay == 250);

    // Hooked loadBGM + playBGM with non-zero delay_ms must still re-apply desired_song_rate_.
    auto load_detour = reinterpret_cast<void (*)(void*, const char*, int)>(
        backend.hooks.at(reinterpret_cast<void*>(&st_ap_load_bgm)));
    auto play_detour = reinterpret_cast<void (*)(void*, bool, int, int)>(
        backend.hooks.at(reinterpret_cast<void*>(&st_ap_play_bgm)));
    auto sched_detour = reinterpret_cast<void (*)(void*, const void*)>(
        backend.hooks.at(reinterpret_cast<void*>(&st_ap_schedule_sfx)));

    audio.set_desired_song_rate(1.25f);
    load_detour(state.provider_buf.data(), "/var/containers/Bundle/Arc-mobile.app/songs/demo/base.ogg", 0);
    ARK_CHECK(audio.is_song_audio_active());
    state.bgm_ch.freq = 48000.0f;
    play_detour(state.provider_buf.data(), false, 0, 320);
    ARK_CHECK(std::fabs(state.bgm_ch.freq - 60000.0f) < 1.0f);

    // Scheduled chart SFX hook must retime using C++ bool getDelay/setDelay ABI.
    state.bgm_ch.pos_ms = 1000;
    ScheduledSfxEvent event{};
    event.time_ms = 2000;
    struct { const ScheduledSfxEvent* first; const ScheduledSfxEvent* last; } event_vec{&event, &event + 1};
    sched_detour(state.provider_buf.data(), &event_vec);
    ARK_CHECK(state.get_delay_calls == 1);
    ARK_CHECK(state.set_delay_calls == 1);
    ARK_CHECK(state.last_set_delay_stop == true);
    // delta=1000ms at 48000Hz / 1.25x = 38400 samples + parent_clock 20000 = 58400
    ARK_CHECK(state.last_set_delay_start == 58400u);
    ARK_CHECK(std::fabs(state.sfx_ch.freq - 44100.0f * 1.25f) < 1.0f);

    // The mock provider never decodes bytes. Use a known existing file to exercise
    // the actual override resolution and media/source conversion through its hooks.
    const auto fixture = std::filesystem::absolute(__FILE__).generic_string();
    for (const float rate : {0.5f, 1.0f, 2.0f}) {
        ARK_CHECK(audio.register_bgm_source_override("mod.audio", "demo", -1, rate, fixture));
        audio.set_desired_song_rate(rate);
        state.bgm_ch.length_ms = static_cast<uint32_t>(120000 / rate);
        load_detour(state.provider_buf.data(), "songs/demo/base.ogg", 0);
        play_detour(state.provider_buf.data(), false, 0, 0);
        const auto status = audio.rate_status();
        ARK_CHECK(status.source_override && status.source_rate == rate);
        ARK_CHECK(std::fabs(state.bgm_ch.freq - 48000.0f) < 1.0f);
        ARK_CHECK(audio.active_bgm_length_ms() == 120000);
        ARK_CHECK(audio.set_bgm_position(20000, 0));
        ARK_CHECK(state.bgm_ch.pos_ms == static_cast<uint32_t>(20000 / rate));
        ARK_CHECK(audio.get_bgm_position(0) == 20000);
        ARK_CHECK(audio.seek_gameplay_bgm(110000));
        ARK_CHECK(state.bgm_ch.pos_ms == static_cast<uint32_t>(110000 / rate));
        ARK_CHECK(!audio.seek_gameplay_bgm(120000));
    }
    ARK_CHECK(audio.set_bgm_position(1000, 0));
    const int before_schedule = state.set_delay_calls;
    sched_detour(state.provider_buf.data(), &event_vec);
    ARK_CHECK(state.set_delay_calls == before_schedule + 1);
    ARK_CHECK(state.last_set_delay_start == 44000u); // 1000 source ms at 2x
    load_detour(state.provider_buf.data(), "songs/demo/preview.ogg", 0);
    ARK_CHECK(!audio.bgm_override_active() && audio.rate_status().source_rate == 1.0f);
    ARK_CHECK(audio.get_bgm_position(0) == 500);

    audio.uninstall_provider_hooks();
    g_static_ios = nullptr;
}


ARK_REGISTER_TEST(audio_catalog, test_fmod_audio_service_channelgroup_unwrap);
ARK_REGISTER_TEST(audio_catalog, test_audio_provider_and_lua_audio_sdk);
ARK_REGISTER_TEST(audio_catalog, test_safe_mode_essential_audio_redirect_hooks);
ARK_REGISTER_TEST(audio_catalog, test_static_ios_audio_bindings_and_hooks);

} // namespace ark::tests
