#include "support/test_assert.hpp"
#include "support/test_dso.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_runtime_config.hpp"
#include "support/test_nodes.hpp"

#include <array>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "ark_gameplay_api.h"
#include "ark_partner_api.h"
#include "ark_ui_tree_api.h"
#include "ark/core/shadow_vtable_manager.hpp"
#include "ark/core/trace_marker.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "cocos312/node_abi.hpp"
#include "extensions/first_party_extensions.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"
#include "gameplay_service/gameplay_c_abi_bridge.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_telemetry.hpp"
#include "gameplay_service/gameplay_timing_service.hpp"
#include "generated/reflection_descriptors.generated.hpp"
#include "host/runtime_host.hpp"
#include "note_pipeline/note_pipeline_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/ui_tree_service.hpp"

namespace ark::tests {
namespace {

using namespace ark::core;
using namespace ark::runtime;
using G = ark::bindings::GameplaySeams;
using T = ark::bindings::GameplayTimelineOffsets;

template <typename V>
void put_val(std::vector<uint8_t>& buf, size_t off, V v) {
    if (off + sizeof(V) > buf.size()) buf.resize(off + sizeof(V), 0);
    std::memcpy(buf.data() + off, &v, sizeof(V));
}

template <typename V>
V get_val(const std::vector<uint8_t>& buf, size_t off) {
    V v{};
    std::memcpy(&v, buf.data() + off, sizeof(V));
    return v;
}

struct FakeTypeInfo {
    uintptr_t vtable = 0;
    const char* name = nullptr;
};

struct SyntheticAudioState;
SyntheticAudioState* g_syn_audio = nullptr;

struct SyntheticAudioState {
    ~SyntheticAudioState() {
        if (g_syn_audio == this) g_syn_audio = nullptr;
    }

    uint32_t bgm_pos_ms = 0;
    size_t position_queries = 0;
    uint32_t bgm_len_ms = 120000;
    bool bgm_paused = false;
    float base_hz = 44100.0f;
    float cur_hz = 44100.0f;
    int dsp_create_count = 0;
    int fail_dsp_on_call = 0; // 0 = never fail; 2 = fail 2nd create (stage 2)
    int dsp_release_count = 0;
    std::array<float, 2> dsp_pitch{1.0f, 1.0f};
    std::array<void*, 2> attached_dsp{nullptr, nullptr};
    void* fake_sound = reinterpret_cast<void*>(0x11110000);
    void* fake_sys = reinterpret_cast<void*>(0x22220000);
    void* fake_channel = reinterpret_cast<void*>(0x33330000);
    void* fake_group = reinterpret_cast<void*>(0x44440000);
    std::array<void*, 2> fake_dsp_objs{
        reinterpret_cast<void*>(0x55550001),
        reinterpret_cast<void*>(0x55550002),
    };
    std::vector<uint8_t> provider_buf;
    std::vector<uint8_t> bgm_slot_vec;
    int32_t max_seek_ms = 119000;
    bool reject_next_seek = false;
};

int fake_group_num_ch(void* grp, int* count) {
    if (!g_syn_audio || grp != g_syn_audio->fake_group) return 30;
    *count = 1;
    return 0;
}
int fake_group_get_ch(void* grp, int idx, void** ch) {
    if (!g_syn_audio || grp != g_syn_audio->fake_group || idx != 0) return 30;
    *ch = g_syn_audio->fake_channel;
    return 0;
}
int fake_ch_get_freq(void* ch, float* hz) {
    if (!g_syn_audio || ch != g_syn_audio->fake_channel) return 30;
    *hz = g_syn_audio->cur_hz;
    return 0;
}
int fake_ch_set_freq(void* ch, float hz) {
    if (!g_syn_audio || ch != g_syn_audio->fake_channel) return 30;
    g_syn_audio->cur_hz = hz;
    return 0;
}
int fake_ch_get_pos(void* ch, uint32_t* pos, uint32_t) {
    if (!g_syn_audio || ch != g_syn_audio->fake_channel) return 30;
    *pos = g_syn_audio->bgm_pos_ms;
    return 0;
}
int fake_ch_set_pos(void* ch, uint32_t pos, uint32_t) {
    if (!g_syn_audio || ch != g_syn_audio->fake_channel) return 30;
    if (g_syn_audio->reject_next_seek || pos >= g_syn_audio->bgm_len_ms ||
        static_cast<int32_t>(pos) > g_syn_audio->max_seek_ms) {
        return 1;
    }
    g_syn_audio->bgm_pos_ms = pos;
    return 0;
}
int fake_ch_set_paused(void* ch, int paused) {
    if (!g_syn_audio || ch != g_syn_audio->fake_channel) return 30;
    g_syn_audio->bgm_paused = (paused != 0);
    return 0;
}
int fake_ch_get_paused(void* ch, int* paused) {
    if (!g_syn_audio || ch != g_syn_audio->fake_channel) return 30;
    *paused = g_syn_audio->bgm_paused ? 1 : 0;
    return 0;
}
int fake_ch_get_sound(void* ch, void** snd) {
    if (!g_syn_audio || ch != g_syn_audio->fake_channel) return 30;
    *snd = g_syn_audio->fake_sound;
    return 0;
}
int fake_snd_get_len(void* snd, uint32_t* len, uint32_t) {
    if (!g_syn_audio || snd != g_syn_audio->fake_sound) return 30;
    *len = g_syn_audio->bgm_len_ms;
    return 0;
}
int fake_snd_get_defaults(void* snd, float* freq, int* prio) {
    if (!g_syn_audio || snd != g_syn_audio->fake_sound) return 30;
    if (freq) *freq = g_syn_audio->base_hz;
    if (prio) *prio = 128;
    return 0;
}
int fake_ch_get_sys(void* ch, void** sys) {
    if (!g_syn_audio || ch != g_syn_audio->fake_channel) return 30;
    *sys = g_syn_audio->fake_sys;
    return 0;
}
int fake_sys_create_dsp(void* sys, int, void** dsp) {
    if (!g_syn_audio || sys != g_syn_audio->fake_sys) return 30;
    const int call = ++g_syn_audio->dsp_create_count;
    if (g_syn_audio->fail_dsp_on_call != 0 && call >= g_syn_audio->fail_dsp_on_call) {
        *dsp = nullptr;
        return 1; // Simulate FMOD DSP allocation failure on stage 2
    }
    const size_t slot = static_cast<size_t>((call - 1) % 2);
    *dsp = g_syn_audio->fake_dsp_objs[slot];
    return 0;
}
int fake_dsp_set_param(void* dsp, int idx, float val) {
    if (!g_syn_audio || !dsp) return 30;
    if (idx == 0) {
        if (dsp == g_syn_audio->fake_dsp_objs[0]) g_syn_audio->dsp_pitch[0] = val;
        else if (dsp == g_syn_audio->fake_dsp_objs[1]) g_syn_audio->dsp_pitch[1] = val;
    }
    return 0;
}
int fake_ch_add_dsp(void* ch, int idx, void* dsp) {
    if (!g_syn_audio || ch != g_syn_audio->fake_channel || idx < 0 || idx >= 2) return 30;
    g_syn_audio->attached_dsp[static_cast<size_t>(idx)] = dsp;
    return 0;
}
int fake_ch_remove_dsp(void* ch, void* dsp) {
    if (!g_syn_audio || ch != g_syn_audio->fake_channel) return 30;
    for (auto& d : g_syn_audio->attached_dsp) {
        if (d == dsp) d = nullptr;
    }
    return 0;
}
int fake_dsp_release(void* dsp) {
    if (!g_syn_audio || !dsp) return 30;
    ++g_syn_audio->dsp_release_count;
    return 0;
}
void fake_prov_load_bgm(void*, const char*, int) {}
void fake_prov_play_bgm(void*, bool, int, int) {}
void fake_prov_unload_bgm(void*, int) {}
void fake_prov_set_paused(void*, bool p, int) {
    if (g_syn_audio) g_syn_audio->bgm_paused = p;
}
void fake_prov_set_vol(void*, float, int) {}
int fake_prov_get_pos(void*, int) {
    if (g_syn_audio) ++g_syn_audio->position_queries;
    return g_syn_audio ? static_cast<int>(g_syn_audio->bgm_pos_ms) : 0;
}
void fake_prov_set_pos(void*, int pos_ms, int) {
    if (!g_syn_audio) return;
    if (g_syn_audio->reject_next_seek || pos_ms < 0 ||
        static_cast<uint32_t>(pos_ms) >= g_syn_audio->bgm_len_ms ||
        pos_ms > g_syn_audio->max_seek_ms) {
        return; // Leave bgm_pos_ms unchanged so seek_gameplay_bgm detects rejection!
    }
    g_syn_audio->bgm_pos_ms = static_cast<uint32_t>(pos_ms);
}

void bind_synthetic_audio(FmodAudioService& audio, SyntheticAudioState& st) {
    g_syn_audio = &st;
    const auto b = ark::bindings::ResolvedBindings::baseline();
    // Construct AudioProvider buffer with verified BGM channel slot 0 & channel_group pointer
    st.provider_buf.assign(0x400, 0);
    const size_t slot_stride = b.audio.fmod_channel_record_size;
    st.bgm_slot_vec.assign(slot_stride, 0);
    put_val<void*>(st.bgm_slot_vec, b.audio.fmod_channel_in_record_offset, st.fake_channel);
    put_val<void*>(st.provider_buf, b.audio.fmod_channel_vector_offset, st.bgm_slot_vec.data());
    put_val<void*>(st.provider_buf, b.audio.fmod_channel_vector_offset + sizeof(void*),
                   st.bgm_slot_vec.data() + st.bgm_slot_vec.size());
    put_val<void*>(st.provider_buf, b.audio.audio_provider_channel_group_offset, st.fake_group);

    FmodApiTable fmod{};
    fmod.channel_set_frequency = &fake_ch_set_freq;
    fmod.channel_get_frequency = &fake_ch_get_freq;
    fmod.channel_set_position = &fake_ch_set_pos;
    fmod.channel_get_position = &fake_ch_get_pos;
    fmod.channel_set_paused = &fake_ch_set_paused;
    fmod.channel_get_paused = &fake_ch_get_paused;
    fmod.channel_get_current_sound = &fake_ch_get_sound;
    fmod.sound_get_length = &fake_snd_get_len;
    fmod.sound_get_defaults = &fake_snd_get_defaults;
    fmod.group_get_num_channels = &fake_group_num_ch;
    fmod.group_get_channel = &fake_group_get_ch;
    fmod.channel_get_system_object = &fake_ch_get_sys;
    fmod.system_create_dsp_by_type = &fake_sys_create_dsp;
    fmod.dsp_set_parameter_float = &fake_dsp_set_param;
    fmod.channel_add_dsp = &fake_ch_add_dsp;
    fmod.channel_remove_dsp = &fake_ch_remove_dsp;
    fmod.dsp_release = &fake_dsp_release;
    audio.bind_api_table(fmod);

    AudioProviderApiTable prov{};
    prov.load_bgm = &fake_prov_load_bgm;
    prov.play_bgm = &fake_prov_play_bgm;
    prov.unload_bgm = &fake_prov_unload_bgm;
    prov.set_bgm_paused = &fake_prov_set_paused;
    prov.set_bgm_volume = &fake_prov_set_vol;
    prov.get_bgm_position = &fake_prov_get_pos;
    prov.set_bgm_position = &fake_prov_set_pos;
    audio.bind_provider_table(prov, /*gameplay_bgm_layout_verified=*/true);
    audio.set_provider_override(st.provider_buf.data());
}

struct SyntheticGameplayRig {
    std::vector<uint8_t> scene_buf;
    std::vector<uint8_t> game_buf;
    std::vector<uint8_t> timeline_buf;
    std::vector<uint8_t> score_buf;
    std::vector<uint8_t> chart_buf;
    std::vector<uint8_t> visual_buf;
    std::vector<void*> all_notes;

    SyntheticGameplayRig(int32_t initial_time_ms = 10000, int32_t audio_offset_ms = 0) {
        scene_buf.assign(0x600, 0);
        game_buf.assign(0x200, 0);
        timeline_buf.assign(0x100, 0);
        score_buf.assign(0x200, 0);
        chart_buf.assign(0x200, 0);
        visual_buf.assign(0x400, 0);

        // Configure GameTimeline in steady-clock audio mode so seek_to_ms updates time cleanly
        put_val<int32_t>(timeline_buf, G::kTimelineStartMonoMsOffset, 0);
        put_val<int32_t>(timeline_buf, G::kTimelineOverrideMsOffset, initial_time_ms);
        put_val<int32_t>(timeline_buf, G::kTimelineAudioOffsetMsOffset, audio_offset_ms);
        put_val<uint8_t>(timeline_buf, G::kTimelineUseOverrideOffset, 1);
        put_val<uint8_t>(timeline_buf, G::kTimelineAudioStartedOffset, 1);
        put_val<int32_t>(timeline_buf, G::kTimelineRawAudioMsOffset, std::max(0, initial_time_ms - audio_offset_ms));
        put_val<int32_t>(timeline_buf, G::kTimelineAudioStartChartMsOffset, audio_offset_ms);
        put_val<uint8_t>(timeline_buf, T::kClockArrivedOffset, 1);
        put_val<int32_t>(timeline_buf, T::kClockOffsetField, audio_offset_ms);
        put_val<int32_t>(timeline_buf, T::kClockCurrentOffset, initial_time_ms + audio_offset_ms);

        put_val<int32_t>(chart_buf, G::kLogicChartAudioOffsetOffset, audio_offset_ms);
        put_val<float>(score_buf, G::kGameStateHpOffset, 100.0f);
        put_val<int32_t>(score_buf, G::kGameStateScoreOffset, 5000000);

        put_val<void*>(game_buf, G::kGameLogicChartOffset, chart_buf.data());
        put_val<void*>(game_buf, G::kGameTimelineOffset, timeline_buf.data());
        put_val<void*>(game_buf, G::kGameStateOffset, score_buf.data());
        put_val<uint8_t>(game_buf, G::kGameIsPausedOffset, 1);
        put_val<float>(game_buf, G::kGameEnwidenCamFactorOffset, 1.0f);
        put_val<float>(game_buf, G::kGameExtraLanesAlphaOffset, 0.0f);

        put_val<void*>(scene_buf, G::kGameSceneGameModelOffset, game_buf.data());
        put_val<void*>(scene_buf, G::kGameSceneLogicChartOffset, chart_buf.data());
        put_val<void*>(scene_buf, G::kGameSceneVisualHandlerOffset, visual_buf.data());
        put_val<int32_t>(scene_buf, G::kGameSceneGameModeOffset, 0); // NormalSingle
        put_val<uint8_t>(scene_buf, G::kGameSceneIsPausedOffset, 1);
        put_val<uint8_t>(scene_buf, G::kGameSceneIsFinishedOffset, 0);
    }

    void sync_notes_vector() {
        void** beg = all_notes.empty() ? nullptr : all_notes.data();
        void** end = beg ? (beg + all_notes.size()) : nullptr;
        put_val<void**>(chart_buf, G::kLogicChartAllNotesBeginOffset, beg);
        put_val<void**>(chart_buf, G::kLogicChartAllNotesEndOffset, end);
        put_val<void**>(chart_buf, G::kLogicChartAllNotesEndOffset + sizeof(void*), end);
        put_val<void**>(game_buf, G::kGameNotesVectorBeginOffset, beg);
        put_val<void**>(game_buf, G::kGameNotesVectorEndOffset, end);
    }
};

// -----------------------------------------------------------------------------
// WP-2.3.0-A Test 1: GameplayEligibilitySnapshot + Confirmable Preview Transaction
// -----------------------------------------------------------------------------
void test_wp230a_eligibility_and_preview_transactions() {
    auto ops = std::make_unique<MockNodeOps>();
    CocosBridge bridge(std::move(ops));
    OnlineSyncIsolator isolator;
    SyntheticAudioState audio_st;
    FmodAudioService audio;
    audio_st.bgm_pos_ms = 10000;
    audio_st.bgm_paused = true;
    bind_synthetic_audio(audio, audio_st);

    DummyBinaryImage dummy_img;
    RttiResolver resolver(dummy_img);
    NullHookBackend hook_backend;
    NativeHookRegistry hook_reg(&dummy_img, &hook_backend);
    GameplayTelemetryService telemetry(resolver, hook_reg);
    GameplayTimingService timing(&audio, &isolator);
    GameplayContext gctx(&bridge, &isolator);
    gctx.bind_auxiliary_services(&audio, &telemetry);
    gctx.bind_timing(&timing);

    // Export C-ABI v1.6 ArkGameplayAPI
    ModBus bus;
    GameplayCAbiBridgeConfig ccfg{};
    ccfg.gameplay = &gctx;
    ccfg.timing = &timing;
    ccfg.telemetry = &telemetry;
    ccfg.isolator = &isolator;
    ccfg.cocos_bridge = &bridge;
    GameplayCAbiBridge cbridge(ccfg);
    ARK_CHECK(cbridge.export_to_mod_bus(bus));
    ArkModApiExport exp{};
    ARK_CHECK(bus.import_native_api(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                    ARK_GAMEPLAY_API_VERSION, &exp));
    const auto* gapi = static_cast<const ArkGameplayAPI*>(exp.api_table);
    ARK_CHECK(gapi != nullptr && gapi->api_version >= 0x00010006u);
    ARK_CHECK(ARK_API_HAS_FIELD(gapi, ArkGameplayAPI, get_eligibility));
    ARK_CHECK(ARK_API_HAS_FIELD(gapi, ArkGameplayAPI, execute_preview_transaction));
    ARK_CHECK(ARK_API_HAS_FIELD(gapi, ArkGameplayAPI, cancel_preview));
    ARK_CHECK(ARK_API_HAS_FIELD(gapi, ArkGameplayAPI, prepare_segment_strict));

    // 1. Inactive scene eligibility
    {
        const auto s = gctx.get_eligibility();
        ARK_CHECK(!s.active && s.mode == GameplaySessionMode::Inactive);
        ARK_CHECK(s.mode_name == "inactive" && s.deny_code == "inactive");
        ARK_CHECK(!s.practice_eligible && !s.preview_eligible);
    }

    SyntheticGameplayRig rig(10000, 0);
    gctx.attach_game_scene(rig.scene_buf.data(), "testify", 2);
    gctx.mark_gameplay_entered(rig.scene_buf.data());
    const uint64_t gen1 = gctx.scene_generation();
    ARK_CHECK(gen1 == 1);

    // 2. Standard sandbox mode MUST deny practice & preview
    {
        const auto s = gctx.get_eligibility();
        ARK_CHECK(s.active && s.mode == GameplaySessionMode::NormalSingle);
        ARK_CHECK(!s.offline_sandbox && !s.preview_eligible && !s.practice_eligible);
        ARK_CHECK(s.deny_code == "not_offline");
    }

    // 3. Switch to Offline sandbox and test all non-normal session modes
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    audio.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    // Check native game_mode classification: 1=world, 2=course, 3=linkplay, 4=challenge
    const std::array<std::pair<int32_t, const char*>, 4> mode_cases{{
        {1, "world"}, {2, "course"}, {3, "linkplay"}, {4, "challenge"},
    }};
    for (const auto& [gm_code, expected_name] : mode_cases) {
        put_val<int32_t>(rig.scene_buf, G::kGameSceneGameModeOffset, gm_code);
        const auto s = gctx.get_eligibility();
        ARK_CHECK(s.mode_name == expected_name);
        ARK_CHECK(!s.preview_eligible && !s.practice_eligible);
        ARK_CHECK(s.deny_code == std::string("mode_") + expected_name);
    }
    put_val<int32_t>(rig.scene_buf, G::kGameSceneGameModeOffset, 0);

    // SpecialScene modifier present -> special_scene
    int dummy_mod = 1;
    put_val<void*>(rig.scene_buf, G::kGameSceneSpecialModifierOffset, &dummy_mod);
    ARK_CHECK(gctx.get_eligibility().mode == GameplaySessionMode::SpecialScene);
    ARK_CHECK(gctx.get_eligibility().deny_code == "mode_special_scene");
    put_val<void*>(rig.scene_buf, G::kGameSceneSpecialModifierOffset, nullptr);

    // Degraded (missing GameModel and no pre-init song_ptr) -> degraded
    put_val<void*>(rig.scene_buf, G::kGameSceneGameModelOffset, nullptr);
    ARK_CHECK(gctx.get_eligibility().mode == GameplaySessionMode::Degraded);

    // Pre-init GameScene::onEnter() (GameScene::GameScene populated song_ptr_ & game_mode_,
    // while GameScene::init() has not yet created GameModel):
    // MUST classify normal_single & allow practice_eligible, while gating preview_eligible until GameModel exists!
    int dummy_song = 1;
    put_val<void*>(rig.scene_buf, G::kGameSceneSongPtrOffset, &dummy_song);
    {
        const auto pre = gctx.get_eligibility();
        ARK_CHECK(pre.active && pre.mode == GameplaySessionMode::NormalSingle);
        ARK_CHECK(pre.mode_name == "normal_single");
        ARK_CHECK(!pre.preview_eligible);
        // Non-normal modes (e.g. World) MUST still be denied pre-init.
        put_val<int32_t>(rig.scene_buf, G::kGameSceneGameModeOffset, 1);
        const auto pre_world = gctx.get_eligibility();
        ARK_CHECK(pre_world.mode == GameplaySessionMode::World && pre_world.deny_code == "mode_world");
        ARK_CHECK(!pre_world.practice_eligible && !pre_world.preview_eligible);
        put_val<int32_t>(rig.scene_buf, G::kGameSceneGameModeOffset, 0);
    }
    // Once GameScene::init() completes, a still-missing GameModel MUST be reported as Degraded!
    gctx.mark_game_scene_initialized(rig.scene_buf.data());
    ARK_CHECK(gctx.get_eligibility().mode == GameplaySessionMode::Degraded);
    ARK_CHECK(!gctx.get_eligibility().practice_eligible);
    put_val<void*>(rig.scene_buf, G::kGameSceneSongPtrOffset, nullptr);
    put_val<void*>(rig.scene_buf, G::kGameSceneGameModelOffset, rig.game_buf.data());

    // Finished scene -> denied
    put_val<uint8_t>(rig.scene_buf, G::kGameSceneIsFinishedOffset, 1);
    ARK_CHECK(gctx.get_eligibility().deny_code == "scene_finished");
    put_val<uint8_t>(rig.scene_buf, G::kGameSceneIsFinishedOffset, 0);

    // ShadowVTable canonicalization check: classify_logic_note MUST remain accurate while tracked by ShadowVTableManager!
    {
        struct FakeLogicNote {
            virtual ~FakeLogicNote() = default;
            virtual int tag() const { return 7; }
        };
        FakeLogicNote tap_obj{};
        void** orig_vt = *reinterpret_cast<void***>(&tap_obj);
        gctx.set_note_vtables(reinterpret_cast<uintptr_t>(orig_vt), 0, 0, 0, 0);
        ARK_CHECK(gctx.classify_note(&tap_obj) == NoteKind::Tap);

        ShadowVTableManager shadow;
        ARK_CHECK(shadow.track(&tap_obj, ShadowVTableManager::Target{orig_vt, 2, true}, [](void*) {}));
        ARK_CHECK(*reinterpret_cast<void***>(&tap_obj) != orig_vt);
        ARK_CHECK(gctx.classify_note(&tap_obj) == NoteKind::Tap);
        ARK_CHECK(shadow.detach(&tap_obj));
    }

    // NormalSingle in Offline mode -> preview_eligible == true (C-ABI matches C++)
    {
        ArkGameplayEligibilitySnapshot csnap{};
        ARK_CHECK(gapi->get_eligibility(&csnap));
        ARK_CHECK(csnap.active == 1 && csnap.offline_sandbox == 1 && csnap.preview_eligible == 1);
        ARK_CHECK(std::string_view(csnap.mode_name) == "normal_single");
        ARK_CHECK(csnap.scene_generation == gen1 && csnap.chart_revision == 1);
    }

    // 4. Confirmable Preview Transaction: rapid drag + stale rejection + rollback + cancel + irreversible NOT SAVED!
    TestLuaBindings sb;
    sb.gameplay = &gctx;
    sb.timing = &timing;
    sb.audio = &audio;
    sb.isolator = &isolator;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua(sb);
    std::string err;

    ARK_CHECK(lua.execute_script("mod.practice_v23", 10, R"LUA(
        local el = ark.game.get_eligibility()
        assert(el.active == true and el.mode == "normal_single" and el.preview_eligible == true)
        assert(el.scene_generation == ark.game.get_scene_generation())

        -- Rapid drag sequence: preview_id 1 -> 2 -> 3
        local r1 = ark.game.preview_seek({ preview_id = 1, target_ms = 25000, scene_generation = el.scene_generation, chart_revision = el.chart_revision })
        assert(r1.ok == true and r1.settled_ms == 25000 and r1.audio_paused == true and r1.not_saved_latched == true)
        local r3 = ark.game.preview_seek({ preview_id = 3, target_ms = 42000, scene_generation = el.scene_generation })
        assert(r3.ok == true and r3.settled_ms == 42000 and r3.preview_id == 3 and r3.audio_paused == true)

        -- Stale out-of-order preview_id=2 MUST be rejected cleanly without moving settled_ms!
        local r2 = ark.game.preview_seek({ preview_id = 2, target_ms = 18000, scene_generation = el.scene_generation })
        assert(r2.ok == false and r2.stale_rejected == true and r2.error_code == "stale_preview_id")
        assert(r2.settled_ms == 42000)

        -- Stale scene_generation & chart_revision MUST be rejected!
        local rg = ark.game.preview_seek({ preview_id = 4, target_ms = 30000, scene_generation = el.scene_generation + 99 })
        assert(rg.ok == false and rg.stale_rejected == true and rg.error_code == "stale_scene_generation")
        local rr = ark.game.preview_seek({ preview_id = 4, target_ms = 30000, chart_revision = 999 })
        assert(rr.ok == false and rr.stale_rejected == true and rr.error_code == "stale_chart_revision")
    )LUA", &err));
    ARK_CHECK(audio_st.bgm_paused);
    ARK_CHECK(audio_st.bgm_pos_ms == 42000);
    ARK_CHECK(isolator.should_force_result_not_saved());

    // Seek failure (BGM rejects out-of-range target 999999) -> atomic rollback to 42000 + paused audio!
    {
        ArkGameplayPreviewRequest bad_req{};
        bad_req.preview_id = 5;
        bad_req.target_ms = 999999;
        bad_req.expected_scene_generation = gen1;
        bad_req.keep_audio_paused = 1;
        bad_req.reset_notes = 1;
        ArkGameplayPreviewResult bad_res{};
        ARK_CHECK(!gapi->execute_preview_transaction(&bad_req, &bad_res));
        ARK_CHECK(bad_res.ok == 0 && bad_res.rolled_back == 1 && bad_res.audio_paused == 1);
        ARK_CHECK(bad_res.settled_ms == 42000);
        ARK_CHECK(std::string_view(bad_res.error_code) == "seek_failed");
        ARK_CHECK(audio_st.bgm_paused);
    }

    // Cancel preview -> restores original 10000 ms anchor, keeps BGM paused, AND keeps NOT SAVED latched!
    ARK_CHECK(lua.execute_script("mod.practice_v23", 10, R"LUA(
        local cres = ark.game.cancel_preview()
        assert(cres.ok == true and cres.settled_ms == 10000 and cres.audio_paused == true and cres.not_saved_latched == true)
    )LUA", &err));
    ARK_CHECK(audio_st.bgm_pos_ms == 10000);
    ARK_CHECK(audio_st.bgm_paused);
    ARK_CHECK(isolator.should_force_result_not_saved());

    const auto already_cancelled = gctx.cancel_preview();
    ARK_CHECK(already_cancelled.ok && already_cancelled.settled_ms == 10000);
    const auto explicit_restore = gctx.cancel_preview(12000);
    ARK_CHECK(explicit_restore.ok && explicit_restore.settled_ms == 12000);

    // Re-attaching a new GameScene increments scene_generation monotonically
    gctx.detach_game_scene(rig.scene_buf.data());
    gctx.attach_game_scene(rig.scene_buf.data(), "testify", 3);
    ARK_CHECK(gctx.scene_generation() == gen1 + 1);
    gctx.detach_game_scene(rig.scene_buf.data());
    cbridge.unexport();
}

// -----------------------------------------------------------------------------
// WP-2.3.0-A Test 2: Strict A & B Cutoffs (Cross-A/B Long Notes, B vs B+1, 6K, -AudioOffset, Low-FPS Gate)
// -----------------------------------------------------------------------------
struct Wp230aSegmentRig {
    CocosBridge bridge{std::make_unique<MockNodeOps>()};
    OnlineSyncIsolator isolator;
    SyntheticAudioState audio_st;
    FmodAudioService audio;
    GameplayTimingService timing{&audio, &isolator};
    GameplayContext gctx{&bridge, &isolator};
    NotePipelineService note_pipeline;
    SyntheticGameplayRig rig{10000, -120};

    FakeTypeInfo ti_tap{0, "12LogicTapNote"}, ti_hold{0, "13LogicHoldNote"}, ti_arc{0, "12LogicArcNote"};
    FakeTypeInfo ti_at{0, "15LogicArcTapNote"}, ti_cam{0, "23LogicCameraControlEvent"}, ti_sc{0, "20LogicSceneControlEvent"};
    FakeTypeInfo ti_render_hold{0, "14RenderHoldNote"}, ti_render_arc{0, "13RenderArcNote"};
    uintptr_t vt_tap_arr[2]{}, vt_hold_arr[2]{}, vt_arc_arr[2]{}, vt_at_arr[2]{}, vt_cam_arr[2]{}, vt_sc_arr[2]{};
    std::vector<uint8_t> arc_group{std::vector<uint8_t>(0x20)}, track_layer{std::vector<uint8_t>(0x400)};
    std::array<void*, 1> timing_groups{};
    std::vector<uint8_t> tap_before_a, tap_at_a, tap_at_b, tap_after_b, noinput_tap;
    std::vector<uint8_t> hold_cross_a, hold_pts;
    std::vector<uint8_t> arc_cross_b, arc_color{std::vector<uint8_t>(0x40)}, arc_chain{std::vector<uint8_t>(0x30)}, arc_pts;
    std::array<void*, 1> colors{};
    std::vector<uint8_t> arctap_at_b, arctap_after_b;
    std::vector<void*> arc_taps_vec;
    std::array<void*, 194> node_vtable_storage{}, render_hold_vtable{}, render_arc_vtable{};
    std::vector<uint8_t> render_hold{std::vector<uint8_t>(0x400)}, render_arc{std::vector<uint8_t>(0x400)};
    std::vector<uint8_t> arc_body{std::vector<uint8_t>(0x400)}, arc_segment{std::vector<uint8_t>(0x400)};
    std::vector<uint8_t> late_segment{std::vector<uint8_t>(0x400)}, arc_marker{std::vector<uint8_t>(0x400)};
    std::array<void*, 1> segments{};
    std::array<void**, 3> segment_vector{};
    std::vector<uint8_t> sc_enwiden_cam, sc_enwiden_lane, camera_after_b;
    const bindings::RawVec3 original_start{12.0f, 3.0f, 40.0f};
    static constexpr size_t kVisibleOff = bindings::CocosNodeOffsets::kVisible;
    static constexpr size_t kOpacityOff = bindings::CocosNodeOffsets::kRealOpacity;

    static uint8_t pt_judged(const std::vector<uint8_t>& pts, size_t idx) {
        return pts[idx * G::kLogicLongNoteJudgePtStride + G::kLogicLongNoteJudgePtJudgedOff];
    }

    static std::vector<uint8_t> make_note(void* vt, int32_t start_ms, int32_t end_ms) {
        std::vector<uint8_t> n(0x180, 0);
        put_val<void*>(n, 0, vt);
        put_val<int32_t>(n, G::kLogicNoteStartTimeMsOffset, start_ms);
        put_val<int32_t>(n, G::kLogicNoteEndTimeMsOffset, end_ms);
        put_val<int32_t>(n, G::kLogicNoteJudgeResultOffset, -1);
        return n;
    }

    static PrepareSegmentOptions default_ab_opts() {
        PrepareSegmentOptions opts{};
        opts.lead_real_ms = 2000;
        opts.freeze_enwiden = true;
        opts.suppress_until_start = true;
        opts.strict_end_ms = 12000;
        return opts;
    }

    Wp230aSegmentRig() {
        isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        audio_st.bgm_pos_ms = 10000;
        bind_synthetic_audio(audio, audio_st);
        audio.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        gctx.bind_auxiliary_services(&audio, nullptr);
        gctx.bind_timing(&timing);
        gctx.bind_note_pipeline(&note_pipeline);
        note_pipeline.add_render_transform("test.arc_opacity", 0, [](RenderTransformContext& ctx) { ctx.alpha *= 0.8f; });

        vt_tap_arr[0] = reinterpret_cast<uintptr_t>(&ti_tap);
        vt_hold_arr[0] = reinterpret_cast<uintptr_t>(&ti_hold);
        vt_arc_arr[0] = reinterpret_cast<uintptr_t>(&ti_arc);
        vt_at_arr[0] = reinterpret_cast<uintptr_t>(&ti_at);
        vt_cam_arr[0] = reinterpret_cast<uintptr_t>(&ti_cam);
        vt_sc_arr[0] = reinterpret_cast<uintptr_t>(&ti_sc);
        void *vt_tap = &vt_tap_arr[1], *vt_hold = &vt_hold_arr[1], *vt_arc = &vt_arc_arr[1];
        void *vt_at = &vt_at_arr[1], *vt_cam = &vt_cam_arr[1], *vt_sc = &vt_sc_arr[1];
        gctx.set_note_vtables(reinterpret_cast<uintptr_t>(vt_tap), reinterpret_cast<uintptr_t>(vt_hold),
                              reinterpret_cast<uintptr_t>(vt_arc), reinterpret_cast<uintptr_t>(vt_at), 0);
        gctx.set_rewind_vtables(reinterpret_cast<uintptr_t>(vt_cam), reinterpret_cast<uintptr_t>(vt_sc), 0, 0);

        auto seek_bindings = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
        seek_bindings->gameplay.timeline_music_start_offset = G::kTimelineMusicStartOffset;
        seek_bindings->gameplay.arc_segment_start_position_offset = G::kArcSegmentStartPositionOffset;
        seek_bindings->gameplay.render_arc_force_clip_offset = G::kRenderArcForceClipOffset;
        seek_bindings->gameplay.timing_group_render_end_ms_offset = G::kTimingGroupRenderEndMsOffset;
        seek_bindings->gameplay.track_layer_render_time_ms_offset = G::kTrackLayerRenderTimeMsOffset;
        seek_bindings->gameplay.arc_color_touch_owner_offset = G::kArcColorTouchOwnerOffset;
        seek_bindings->gameplay.arc_color_release_time_offset = G::kArcColorReleaseTimeOffset;
        seek_bindings->gameplay.arc_color_touch_claimed_offset = G::kArcColorTouchClaimedOffset;
        seek_bindings->gameplay.logic_arc_started_offset = G::kLogicArcStartedOffset;
        seek_bindings->gameplay.logic_arc_end_handled_offset = G::kLogicArcEndHandledOffset;
        gctx.set_bindings(seek_bindings);
        note_pipeline.set_bindings(seek_bindings);

        timing_groups = {arc_group.data()};
        put_val(rig.chart_buf, G::kLogicChartTimingGrpBeginOffset, timing_groups.data());
        put_val(rig.chart_buf, G::kLogicChartTimingGrpEndOffset, timing_groups.data() + timing_groups.size());
        put_val(rig.scene_buf, G::kGameSceneTrackLayerOffset, track_layer.data());
        put_val<int32_t>(arc_group, G::kTimingGroupRenderEndMsOffset, 13500);
        arc_group[G::kTimingGroupHiddenFlagOffset] = 1;

        tap_before_a = make_note(vt_tap, 4500, 4500);
        tap_at_a = make_note(vt_tap, 5000, 5000);
        tap_at_b = make_note(vt_tap, 12000, 12000);
        tap_after_b = make_note(vt_tap, 12001, 12001);
        noinput_tap = make_note(vt_tap, 5100, 5100);
        noinput_tap[G::kLogicNoteGroupHiddenOffset] = 1;
        for (auto* tap : {&tap_before_a, &tap_at_a, &tap_at_b, &tap_after_b}) (*tap)[G::kLogicNoteActiveFlagOffset] = 1;

        hold_cross_a = make_note(vt_hold, 4000, 6500);
        hold_cross_a[G::kLogicNoteActiveFlagOffset] = 1;
        hold_pts.assign(5 * G::kLogicLongNoteJudgePtStride, 0);
        const std::array<int32_t, 5> hold_times{4200, 4800, 5000, 5600, 6200};
        for (size_t i = 0; i < hold_times.size(); ++i)
            put_val<int32_t>(hold_pts, i * G::kLogicLongNoteJudgePtStride + G::kLogicLongNoteJudgePtTimeOff, hold_times[i]);
        put_val<uint8_t*>(hold_cross_a, G::kLogicLongNoteJudgePtsBeginOff, hold_pts.data());
        put_val<uint8_t*>(hold_cross_a, G::kLogicLongNoteJudgePtsEndOff, hold_pts.data() + hold_pts.size());

        arc_cross_b = make_note(vt_arc, 11000, 13500);
        arc_cross_b[G::kLogicNoteActiveFlagOffset] = 1;
        colors = {arc_color.data()};
        put_val(rig.chart_buf, G::kLogicChartArcGroupsBeginOffset, colors.data());
        put_val(rig.chart_buf, G::kLogicChartArcGroupsEndOffset, colors.data() + colors.size());
        put_val(arc_cross_b, G::kLogicArcGroupPtrOffset, arc_chain.data());
        put_val<int32_t>(arc_color, G::kArcColorTouchOwnerOffset, -1);
        put_val<int32_t>(arc_color, 0x18, 2);
        put_val<uint64_t>(arc_chain, 0x20, 0x123456789abc);
        gctx.bind_arc_color_release_touch(+[](void* color, int32_t touch_id, int32_t release_time) {
            ARK_CHECK(touch_id == 374);
            ARK_CHECK(bindings::detail::read_mem<int32_t>(color, G::kArcColorTouchOwnerOffset) == touch_id);
            bindings::detail::write_mem<int32_t>(color, G::kArcColorTouchOwnerOffset, -1);
            bindings::detail::write_mem<int32_t>(color, G::kArcColorReleaseTimeOffset, release_time);
        });
        arc_pts.assign(4 * G::kLogicLongNoteJudgePtStride, 0);
        const std::array<int32_t, 4> arc_times{11200, 12000, 12001, 13000};
        for (size_t i = 0; i < arc_times.size(); ++i)
            put_val<int32_t>(arc_pts, i * G::kLogicLongNoteJudgePtStride + G::kLogicLongNoteJudgePtTimeOff, arc_times[i]);
        put_val<uint8_t*>(arc_cross_b, G::kLogicLongNoteJudgePtsBeginOff, arc_pts.data());
        put_val<uint8_t*>(arc_cross_b, G::kLogicLongNoteJudgePtsEndOff, arc_pts.data() + arc_pts.size());

        arctap_at_b = make_note(vt_at, 12000, 12000);
        arctap_after_b = make_note(vt_at, 12001, 12001);
        arc_taps_vec = {arctap_at_b.data(), arctap_after_b.data()};
        put_val<void**>(arc_cross_b, G::kLogicArcArcTapsBeginOffset, arc_taps_vec.data());
        put_val<void**>(arc_cross_b, G::kLogicArcArcTapsEndOffset, arc_taps_vec.data() + arc_taps_vec.size());
        put_val<void**>(arc_cross_b, G::kLogicArcArcTapsEndOffset + sizeof(void*), arc_taps_vec.data() + arc_taps_vec.size());

        void** node_vtable = node_vtable_storage.data() + 2;
        node_vtable[bindings::CocosNodeSlots::kSetVisible] = reinterpret_cast<void*>(+[](void* node, bool visible) {
            static_cast<uint8_t*>(node)[bindings::CocosNodeOffsets::kVisible] = visible;
        });
        node_vtable[bindings::CocosNodeSlots::kSetOpacity] = reinterpret_cast<void*>(+[](void* node, uint8_t opacity) {
            static_cast<uint8_t*>(node)[bindings::CocosNodeOffsets::kRealOpacity] = opacity;
        });
        render_hold_vtable = node_vtable_storage;
        render_hold_vtable[1] = &ti_render_hold;
        render_hold[kOpacityOff] = 220;
        put_val<void*>(render_hold, 0, render_hold_vtable.data() + 2);
        put_val<void*>(render_hold, G::kRenderNoteLogicNoteOffset, hold_cross_a.data());
        put_val<void*>(hold_cross_a, G::kLogicNoteRenderNoteOffset, render_hold.data());

        render_arc_vtable = node_vtable_storage;
        render_arc_vtable[1] = &ti_render_arc;
        render_arc[kOpacityOff] = 225;
        for (auto* node : {&arc_body, &arc_segment, &late_segment, &arc_marker}) put_val<void*>(*node, 0, node_vtable);
        put_val<void*>(render_arc, 0, render_arc_vtable.data() + 2);
        segments = {arc_segment.data()};
        segment_vector = {segments.data(), segments.data() + 1, segments.data() + 1};
        put_val<void*>(arc_body, bindings::CocosNodeOffsets::kChildrenPtr, segment_vector.data());
        put_val<void*>(render_arc, bindings::ChartCompilationSignatures::kRenderArcMeshChildOffset, arc_body.data());
        put_val<void*>(render_arc, G::kRenderArcCapSpriteOffset, arc_marker.data());
        put_val<void*>(render_arc, G::kRenderNoteLogicNoteOffset, arc_cross_b.data());
        put_val<void*>(arc_cross_b, G::kLogicNoteRenderNoteOffset, render_arc.data());
        put_val(arc_segment, G::kArcSegmentStartPositionOffset, original_start);
        gctx.bind_arc_segment_set_start(+[](void* node, const bindings::RawVec3* start) {
            bindings::detail::write_mem(node, G::kArcSegmentStartPositionOffset, *start);
        });

        sc_enwiden_cam = make_note(vt_sc, 2000, 2000);
        put_val<int32_t>(sc_enwiden_cam, G::kLogicSceneControlTypeOffset, 5);
        put_val<float>(sc_enwiden_cam, G::kLogicSceneControlParam1Offset, 500.0f);
        put_val<int32_t>(sc_enwiden_cam, G::kLogicSceneControlParam2Offset, 1);
        sc_enwiden_lane = make_note(vt_sc, 2000, 2000);
        put_val<int32_t>(sc_enwiden_lane, G::kLogicSceneControlTypeOffset, 6);
        put_val<float>(sc_enwiden_lane, G::kLogicSceneControlParam1Offset, 500.0f);
        put_val<int32_t>(sc_enwiden_lane, G::kLogicSceneControlParam2Offset, 1);
        camera_after_b = make_note(vt_cam, 12500, 13000);

        rig.all_notes = {
            tap_before_a.data(), tap_at_a.data(), tap_at_b.data(), tap_after_b.data(), noinput_tap.data(),
            hold_cross_a.data(), arc_cross_b.data(), sc_enwiden_cam.data(), sc_enwiden_lane.data(), camera_after_b.data(),
        };
        rig.sync_notes_vector();
        gctx.attach_game_scene(rig.scene_buf.data(), "testify", 3);
        gctx.mark_gameplay_entered(rig.scene_buf.data());
    }

    ~Wp230aSegmentRig() { gctx.detach_game_scene(rig.scene_buf.data()); }
};

void test_wp230a_strict_ab_cutoff_6k_and_low_fps_gate() {
    Wp230aSegmentRig f;
    const auto opts = Wp230aSegmentRig::default_ab_opts();
    put_val<int32_t>(f.rig.score_buf, G::kGameStateLostOffset, 3);
    put_val<int32_t>(f.rig.score_buf, G::kGameStateLostShadowOffset, 18);
    ARK_CHECK(f.gctx.prepare_segment(5000, opts));
    ARK_CHECK(get_val<int32_t>(f.rig.score_buf, G::kGameStateLostOffset) == 0 &&
              get_val<int32_t>(f.rig.score_buf, G::kGameStateLostShadowOffset) == 0);
    ARK_CHECK(f.tap_at_a[G::kLogicNoteActiveFlagOffset] == 1 && f.tap_after_b[G::kLogicNoteActiveFlagOffset] == 1 &&
              f.noinput_tap[G::kLogicNoteActiveFlagOffset] == 0 && f.noinput_tap[G::kLogicNoteGroupHiddenOffset] == 1 &&
              f.hold_cross_a[G::kLogicNoteActiveFlagOffset] == 1 && f.arc_cross_b[G::kLogicNoteActiveFlagOffset] == 1 &&
              f.camera_after_b[G::kLogicNoteJudgedFlagOffset] == 0 && f.camera_after_b[G::kLogicNoteGroupHiddenOffset] == 0 &&
              f.sc_enwiden_cam[G::kLogicNoteJudgedFlagOffset] == 1 && f.sc_enwiden_cam[G::kLogicNoteGroupHiddenOffset] == 0);

    // 1. Lead-in seek landed at 5000 - 2000 = 3000ms despite negative AudioOffset (-120ms)
    ARK_CHECK(f.gctx.current_time_ms() == 3000 &&
              f.timing.note_hide_before_ms() == 5000 && f.timing.note_hide_after_ms() == 12000);

    // 2. Tap boundaries & Cross-A Hold / Cross-B Arc & ArcTaps
    ARK_CHECK(f.tap_before_a[G::kLogicNoteJudgedFlagOffset] == 1 && f.tap_before_a[G::kLogicNoteGroupHiddenOffset] == 0);
    ARK_CHECK(f.tap_at_a[G::kLogicNoteJudgedFlagOffset] == 0 && f.tap_at_b[G::kLogicNoteJudgedFlagOffset] == 0);
    ARK_CHECK(f.tap_after_b[G::kLogicNoteJudgedFlagOffset] == 1 && f.tap_after_b[G::kLogicNoteGroupHiddenOffset] == 0);
    ARK_CHECK(Wp230aSegmentRig::pt_judged(f.hold_pts, 0) == 1 && Wp230aSegmentRig::pt_judged(f.hold_pts, 1) == 1 &&
              Wp230aSegmentRig::pt_judged(f.hold_pts, 2) == 0 && Wp230aSegmentRig::pt_judged(f.hold_pts, 3) == 0 &&
              Wp230aSegmentRig::pt_judged(f.hold_pts, 4) == 0);
    ARK_CHECK(Wp230aSegmentRig::pt_judged(f.arc_pts, 0) == 0 && Wp230aSegmentRig::pt_judged(f.arc_pts, 1) == 0 &&
              Wp230aSegmentRig::pt_judged(f.arc_pts, 2) == 1 && Wp230aSegmentRig::pt_judged(f.arc_pts, 3) == 1);
    ARK_CHECK(f.arctap_at_b[G::kLogicNoteJudgedFlagOffset] == 0 &&
              f.arctap_after_b[G::kLogicNoteJudgedFlagOffset] == 1 && f.arctap_after_b[G::kLogicNoteGroupHiddenOffset] == 0);

    // 3. 6K Enwiden frozen + Low-FPS frame spike runtime judgement gate
    ARK_CHECK(std::fabs(get_val<float>(f.rig.game_buf, G::kGameEnwidenCamFactorOffset) - 1.5f) < 1e-4f &&
              std::fabs(get_val<float>(f.rig.game_buf, G::kGameExtraLanesAlphaOffset) - 1.0f) < 1e-4f);
    put_val<int32_t>(f.rig.timeline_buf, G::kTimelineOverrideMsOffset, 12000 - 120);
    ARK_CHECK(f.gctx.current_time_ms() == 12000 &&
              !f.gctx.suppresses_judgement(GameplayContext::JudgementGate::Score, f.rig.score_buf.data()));
    put_val<int32_t>(f.rig.timeline_buf, G::kTimelineOverrideMsOffset, 12050 - 120);
    ARK_CHECK(f.gctx.current_time_ms() == 12050 &&
              f.gctx.suppresses_judgement(GameplayContext::JudgementGate::Score, f.rig.score_buf.data()) &&
              f.gctx.suppresses_judgement(GameplayContext::JudgementGate::Burst, f.rig.score_buf.data()) &&
              f.gctx.suppresses_judgement(GameplayContext::JudgementGate::HitSfx, f.rig.score_buf.data()));
    ARK_CHECK(f.timing.set_note_hide_after_ms(INT32_MAX));
    ARK_CHECK(!f.gctx.suppresses_judgement(GameplayContext::JudgementGate::Score, f.rig.score_buf.data()));
}

void test_wp230a_arc_reset_preview_replay_seek_and_hit_sfx() {
    Wp230aSegmentRig f;
    const auto opts = Wp230aSegmentRig::default_ab_opts();
    ARK_CHECK(f.gctx.prepare_segment(5000, opts));

    // 1. Native miss fade + mod transform + arc state restoration across successive passes
    for (int pass = 0; pass < 2; ++pass) {
        put_val<int32_t>(f.rig.timeline_buf, G::kTimelineOverrideMsOffset, 12000 - 120);
        f.note_pipeline.handle_native_render_update(StockNoteKind::Hold, f.render_hold.data(), 12000,
            +[](void* node, int32_t) { static_cast<uint8_t*>(node)[bindings::CocosNodeOffsets::kRealOpacity] = 110; });
        ARK_CHECK(f.render_hold[Wp230aSegmentRig::kOpacityOff] == 88);
        f.hold_cross_a[G::kLogicArcStartedOffset] = 1;
        f.note_pipeline.handle_native_render_update(StockNoteKind::Arc, f.render_arc.data(), 12000,
            +[](void* node, int32_t) { static_cast<uint8_t*>(node)[bindings::CocosNodeOffsets::kRealOpacity] = 146; });
        ARK_CHECK(f.render_arc[Wp230aSegmentRig::kOpacityOff] == 117);
        put_val(f.arc_segment, G::kArcSegmentStartPositionOffset, bindings::RawVec3{0.0f, 0.0f, -70.0f});
        f.arc_segment[Wp230aSegmentRig::kVisibleOff] = 0;
        f.arc_marker[Wp230aSegmentRig::kVisibleOff] = 1;
        f.render_arc[G::kRenderArcForceClipOffset] = 1;
        f.arc_group[0] = 0;
        f.arc_cross_b[G::kLogicArcStartedOffset] = f.arc_cross_b[G::kLogicArcEndHandledOffset] = 1;
        put_val<int32_t>(f.arc_color, G::kArcColorTouchOwnerOffset, 374);
        put_val<int32_t>(f.arc_color, G::kArcColorReleaseTimeOffset, 11900);
        put_val<int32_t>(f.arc_color, G::kArcColorStateRedTimerOffset, 11950);
        f.arc_color[G::kArcColorTouchClaimedOffset] = 1;
        f.arc_chain[G::kLogicArcGroupLockFlag0Offset] = 1;
        put_val<float>(f.arc_chain, G::kLogicArcGroupLockExpireMsOffset, 12000.0f);

        ARK_CHECK(f.gctx.prepare_segment(5000, opts));
        ARK_CHECK(f.hold_cross_a[G::kLogicArcStartedOffset] == 0 && f.render_hold[Wp230aSegmentRig::kOpacityOff] == 220);
        f.note_pipeline.handle_native_render_update(StockNoteKind::Hold, f.render_hold.data(), 3000, nullptr);
        ARK_CHECK(f.render_hold[Wp230aSegmentRig::kOpacityOff] == 176 && f.render_arc[Wp230aSegmentRig::kOpacityOff] == 225);
        f.note_pipeline.handle_native_render_update(StockNoteKind::Arc, f.render_arc.data(), 3000, nullptr);
        ARK_CHECK(f.render_arc[Wp230aSegmentRig::kOpacityOff] == 180);
        ARK_CHECK(get_val<bindings::RawVec3>(f.arc_segment, G::kArcSegmentStartPositionOffset).z == f.original_start.z);
        ARK_CHECK(f.arc_segment[Wp230aSegmentRig::kVisibleOff] == 1 && f.arc_marker[Wp230aSegmentRig::kVisibleOff] == 0 &&
                  f.render_arc[G::kRenderArcForceClipOffset] == 0 &&
                  f.arc_group[0] == 1 && f.arc_group[G::kTimingGroupHiddenFlagOffset] == 1 &&
                  f.arc_cross_b[G::kLogicArcStartedOffset] == 0 && f.arc_cross_b[G::kLogicArcEndHandledOffset] == 0 &&
                  get_val<int32_t>(f.arc_color, G::kArcColorTouchOwnerOffset) == -1 &&
                  get_val<int32_t>(f.arc_color, G::kArcColorReleaseTimeOffset) == -1 &&
                  get_val<int32_t>(f.arc_color, G::kArcColorStateRedTimerOffset) == -1 &&
                  f.arc_color[G::kArcColorTouchClaimedOffset] == 0 && get_val<int32_t>(f.arc_color, 0x18) == 2 &&
                  f.arc_chain[G::kLogicArcGroupLockFlag0Offset] == 0 &&
                  get_val<float>(f.arc_chain, G::kLogicArcGroupLockExpireMsOffset) == 0.0f &&
                  get_val<uint64_t>(f.arc_chain, 0x20) == 0x123456789abc);
    }

    // 2. Preview seek & cancel restoration
    f.gctx.set_session_mode_override_for_test(GameplaySessionMode::NormalSingle);
    PreviewSeekRequest preview{};
    preview.target_ms = 16000;
    preview.reset_notes = true;
    preview.keep_audio_paused = true;
    ARK_CHECK(f.gctx.execute_preview_transaction(preview).ok && f.arc_group[0] == 0 &&
              get_val<int32_t>(f.track_layer, G::kTrackLayerRenderTimeMsOffset) == 16000);
    f.segments[0] = f.late_segment.data();
    preview.target_ms = 1000;
    ARK_CHECK(f.gctx.execute_preview_transaction(preview).ok && f.late_segment[Wp230aSegmentRig::kVisibleOff] == 1 &&
              f.arc_group[0] == 1 && f.arc_group[G::kTimingGroupHiddenFlagOffset] == 1 &&
              get_val<int32_t>(f.track_layer, G::kTrackLayerRenderTimeMsOffset) == 1000 &&
              f.arctap_after_b[G::kLogicNoteJudgedFlagOffset] == 0 && Wp230aSegmentRig::pt_judged(f.arc_pts, 2) == 0 &&
              std::fabs(get_val<float>(f.rig.game_buf, G::kGameEnwidenCamFactorOffset) - 1.5f) < 1e-4f);
    f.render_arc[Wp230aSegmentRig::kOpacityOff] = 146;
    ARK_CHECK(f.gctx.cancel_preview(11950).ok && f.render_arc[Wp230aSegmentRig::kOpacityOff] == 146 &&
              get_val<int32_t>(f.track_layer, G::kTrackLayerRenderTimeMsOffset) == 11950 &&
              f.arctap_after_b[G::kLogicNoteJudgedFlagOffset] == 1 && Wp230aSegmentRig::pt_judged(f.arc_pts, 2) == 1);

    // 3. Replay checkpoint seek, negative lead-in at 2x rate & AudioManager hit SFX history clear
    f.isolator.set_playfield_controlled(true);
    const ArkReplaySeekState checkpoint{900123, 2, 8, 6, 5, 2, 3, 73.0f, 1, 1, 0, 2};
    const std::array<ArkReplayJudgeEvent, 1> late_tap{{
        {.time_ms = 5050, .note_time_ms = 5000, .note_kind = static_cast<uint8_t>(NoteKind::Tap)},
    }};
    ARK_CHECK(!f.gctx.seek_to_ms(5010, true, false));
    ARK_CHECK(f.gctx.seek_replay_to_ms(5010, &checkpoint, late_tap) && f.gctx.current_time_ms() == 5010);
    ARK_CHECK(f.tap_at_a[G::kLogicNoteJudgedFlagOffset] == 0 &&
              Wp230aSegmentRig::pt_judged(f.hold_pts, 2) == 1 && Wp230aSegmentRig::pt_judged(f.hold_pts, 3) == 0 &&
              get_val<int32_t>(f.rig.score_buf, G::kGameStateScoreOffset) == 900123 &&
              get_val<int32_t>(f.rig.score_buf, G::kGameStateScoreShadowOffset) == 300041 &&
              get_val<int32_t>(f.rig.score_buf, G::kGameStateLostShadowOffset) == 18);
    ARK_CHECK(f.gctx.seek_replay_to_ms(4000, nullptr, {}) &&
              f.tap_at_a[G::kLogicNoteJudgedFlagOffset] == 0 && Wp230aSegmentRig::pt_judged(f.hold_pts, 2) == 0 &&
              get_val<int32_t>(f.rig.score_buf, G::kGameStateScoreOffset) == 0 &&
              get_val<int32_t>(f.rig.score_buf, G::kGameStateLostShadowOffset) == 0);
    f.isolator.set_playfield_controlled(false);

    ARK_CHECK(f.timing.set_clock_rate(2.0f));
    PrepareSegmentOptions from_start{};
    from_start.lead_real_ms = 3000;
    ARK_CHECK(f.gctx.prepare_segment(0, from_start) && f.gctx.current_time_ms() == -6000 && f.audio_st.bgm_pos_ms == 0);

    auto audio_bindings = bindings::ResolvedBindings::baseline();
    audio_bindings.audio.hit_sfx_history_offset = 0x2d8;
    audio_bindings.audio.hold_sfx_history_offset = 0x2f0;
    std::vector<uint8_t> audio_manager(0x340);
    std::array<int32_t, 5> last_hits{11900, 11910, 11920, 11930, 11940};
    for (size_t offset : {audio_bindings.audio.hit_sfx_history_offset, audio_bindings.audio.hold_sfx_history_offset}) {
        put_val(audio_manager, offset, last_hits.data());
        put_val(audio_manager, offset + sizeof(void*), last_hits.data() + 4);
        put_val(audio_manager, offset + 2 * sizeof(void*), last_hits.data() + 5);
    }
    bindings::AudioManagerView(audio_manager.data(), audio_bindings).clear_hit_sfx_history();
    for (size_t offset : {audio_bindings.audio.hit_sfx_history_offset, audio_bindings.audio.hold_sfx_history_offset}) {
        ARK_CHECK(get_val<int32_t*>(audio_manager, offset + sizeof(void*)) == last_hits.data());
        ARK_CHECK(get_val<int32_t*>(audio_manager, offset + 2 * sizeof(void*)) == last_hits.data() + 5);
    }
}

// -----------------------------------------------------------------------------
// WP-2.3.0-A Test 3: Unified 0.25x-2.50x Rate, Dual-Stage PitchShift DSP & Stage-2 Failure Rollback
// -----------------------------------------------------------------------------
void test_wp230a_rate_250x_dual_pitch_dsp_and_stage2_rollback() {
    // 1. Exact PitchShift DSP stage partitioning across 0.25x .. 2.50x
    float s1 = 1.0f, s2 = 1.0f;
    ARK_CHECK(FmodAudioService::compute_pitch_dsp_stages(0.50f, s1, s2) == 1);
    ARK_CHECK(std::fabs(s1 - 2.0f) < 1e-4f);
    ARK_CHECK(FmodAudioService::compute_pitch_dsp_stages(1.38f, s1, s2) == 1);
    ARK_CHECK(std::fabs(s1 - (1.0f / 1.38f)) < 1e-4f);
    ARK_CHECK(FmodAudioService::compute_pitch_dsp_stages(2.00f, s1, s2) == 1);
    ARK_CHECK(std::fabs(s1 - 0.50f) < 1e-4f);

    ARK_CHECK(FmodAudioService::compute_pitch_dsp_stages(2.01f, s1, s2) == 2);
    ARK_CHECK(s1 >= 0.5f && s1 <= 2.0f && std::fabs(s1 * s2 - (1.0f / 2.01f)) < 1e-4f);

    ARK_CHECK(FmodAudioService::compute_pitch_dsp_stages(2.50f, s1, s2) == 2);
    ARK_CHECK(s1 >= 0.5f && s1 <= 2.0f && std::fabs(s1 - std::sqrt(0.4f)) < 1e-4f);
    ARK_CHECK(std::fabs(s1 * s2 - 0.4f) < 1e-4f);
    ARK_CHECK(std::fabs(2.50f * s1 * s2 - 1.0f) < 1e-4f); // Exact pitch preservation at 2.50x!

    // 2. Unified clock/scroll/offset/lead-in/BGM-override 2.50x pipeline
    OnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    SyntheticAudioState audio_st;
    FmodAudioService audio;
    bind_synthetic_audio(audio, audio_st);
    audio.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    audio.set_pitch_preserve(true);

    GameplayTimingService timing(&audio, &isolator);
    timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    ARK_CHECK(timing.set_clock_rate(2.50f));
    ARK_CHECK(std::fabs(timing.clock_rate() - 2.50f) < 1e-4f);
    ARK_CHECK(std::fabs(audio_st.cur_hz - 44100.0f * 2.50f) < 1.0f);
    ARK_CHECK(audio_st.attached_dsp[0] != nullptr && audio_st.attached_dsp[1] != nullptr);
    ARK_CHECK(std::fabs(audio_st.dsp_pitch[0] - std::sqrt(0.4f)) < 1e-4f);
    ARK_CHECK(std::fabs(audio_st.dsp_pitch[1] - std::sqrt(0.4f)) < 1e-4f);
    {
        const auto rst = audio.rate_status();
        ARK_CHECK(std::fabs(rst.requested_rate - 2.50f) < 1e-4f);
        ARK_CHECK(std::fabs(rst.applied_rate - 2.50f) < 1e-4f);
        ARK_CHECK(rst.pitch_dsp_stages == 2 && rst.pitch_preserve && !rst.fallback_active && rst.diagnostic_code.empty());
    }

    ARK_CHECK(timing.set_preserve_scroll_speed(true));
    ARK_CHECK(std::fabs(timing.adjust_chart_scroll_speed(5.0f) - 2.0f) < 1e-4f);
    ARK_CHECK(GameplayTimingService::compute_scaled_timeline_offset(100, 180, 2.50f, true) == 300);
    ARK_CHECK(GameplayContext::compute_segment_lead_start_ms(10000, 2000, 2.50f) == 5000);
    ARK_CHECK(audio.set_bgm_source_override("mod.prac", "testify", 3, 2.50f, "/cache/testify_250.ogg"));
    ARK_CHECK(audio.resolve_bgm_override_for_path("songs/testify/3.ogg") == "/cache/testify_250.ogg");

    // 3. Stage-2 PitchShift DSP creation failure MUST safely roll back BOTH audio and chart clock to 2.00x + diagnostic!
    audio.forget_song();
    audio_st.dsp_create_count = 0;
    audio_st.fail_dsp_on_call = 2; // Stage 1 succeeds, Stage 2 fails!
    audio_st.attached_dsp = {nullptr, nullptr};
    audio_st.dsp_pitch = {1.0f, 1.0f};

    ARK_CHECK(timing.set_clock_rate(2.50f));
    ARK_CHECK(std::fabs(timing.clock_rate() - 2.00f) < 1e-4f);
    ARK_CHECK(std::fabs(audio_st.cur_hz - 44100.0f * 2.00f) < 1.0f);
    ARK_CHECK(audio_st.attached_dsp[0] != nullptr && audio_st.attached_dsp[1] == nullptr);
    ARK_CHECK(std::fabs(audio_st.dsp_pitch[0] - 0.50f) < 1e-4f);

    TestLuaBindings sb;
    sb.audio = &audio;
    sb.timing = &timing;
    sb.isolator = &isolator;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua(sb);
    std::string err;
    ARK_CHECK(lua.execute_script("mod.rate_diag", 10, R"LUA(
        local st = ark.audio.get_rate_status()
        assert(st.source_override == false and st.source_rate == 1.0)
        assert(math.abs(st.requested_rate - 2.50) < 0.01)
        assert(math.abs(st.applied_rate - 2.00) < 0.01)
        assert(st.pitch_dsp_stages == 1)
        assert(st.pitch_preserve == true)
        assert(st.fallback_active == true)
        assert(st.diagnostic_code == "pitch_dsp_stage2_failed")
        assert(math.abs(ark.game.get_clock_rate() - 2.00) < 0.01)
    )LUA", &err));

}

// -----------------------------------------------------------------------------
void test_clock_sampling_and_policy_lifecycle() {
    SyntheticAudioState state;
    FmodAudioService audio;
    bind_synthetic_audio(audio, state);
    audio.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    OnlineSyncIsolator isolation;
    isolation.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    GameplayTimingService timing(&audio, &isolation);
    timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    TestLuaBindings sb;
    sb.timing = &timing;
    sb.isolator = &isolation;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua(sb);
    std::string err;
    ARK_CHECK(lua.execute_script("clock.observer", 0, R"(
        assert(ark.game.get_clock_sample() == nil)
        assert(ark.game.set_timing_policy({
            sample_interval_ms=32, deadband_ms=3, max_step_ms=5, hard_sync_ms=150,
            reject_drift_ms=300, sample_at_unity=true
        }))
        assert(ark.game.set_timing_policy({scale_device_offset=false}))
        assert(not ark.game.set_timing_policy({deadband_ms=150}))
        assert(not ark.game.set_timing_policy({sample_interval_ms=-2}))
        local p = ark.game.get_timing_policy()
        assert(p.deadband_ms == 3 and p.max_step_ms == 5 and p.sample_interval_ms == 32)
        assert(p.reject_drift_ms == 300 and p.sample_at_unity and not p.scale_device_offset)
    )", &err));

    AudioClockSync sync;
    sync.reset(timing.timing_policy());
    state.bgm_pos_ms = 1100;
    ARK_CHECK(sync.poll(audio, 0, 1000, -60, true) == 5);
    for (int ms = 1; ms < 32; ++ms) {
        ARK_CHECK(sync.poll(audio, ms, 1000, -60, true) == 0);
    }
    const auto first = sync.snapshot();
    ARK_CHECK(first && first->drift_ms == 40 && first->sequence == 1 && first->correction_ms == 5);
    ARK_CHECK(state.position_queries == 1);
    ARK_CHECK(sync.poll(audio, 32, 1000, -60, false) == 0);
    ARK_CHECK(state.position_queries == 2 && sync.snapshot()->sequence == 2);
    ARK_CHECK(sync.poll(audio, 64, 1000, -500, true) == 0);
    ARK_CHECK(sync.snapshot()->rejected);
    ARK_CHECK(sync.poll(audio, 96, 1000, -300, true) == -200);
    ARK_CHECK(sync.poll(audio, 128, 1000, -99, true) == 0);
    sync.reset();
    ARK_CHECK(!sync.snapshot());
    ARK_CHECK(sync.poll(audio, 129, 1000, -60, true) == 5);
    state.bgm_pos_ms = 0;
    ARK_CHECK(sync.poll(audio, 161, 1000, 0, true) == 0 && !sync.snapshot());
    timing.unregister_mod("clock.observer");
    ARK_CHECK(!timing.timing_policy().sample_at_unity && timing.timing_policy().sample_interval_ms == -1);
}

// -----------------------------------------------------------------------------
// WP-2.3.0-B Helper: Minimal Temp Storage + RuntimeHost Config
// -----------------------------------------------------------------------------
RuntimeHostConfig make_wp230_runtime_cfg(const std::filesystem::path& tmp_root, MockNodeOps** out_ops = nullptr) {
    return make_test_runtime_config(tmp_root, {
        .with_extensions = true,
        .open_extension_dsos = true,
        .out_ops = out_ops,
    });
}

// -----------------------------------------------------------------------------
// WP-2.3.0-B Test 4: Partner World Step Multiplier Contract (Offline-Only 1x vs 2x + Unload Restore)
// -----------------------------------------------------------------------------
void test_wp230b_partner_world_step_multiplier_contract() {
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_wp230b_world_mult";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);

    RuntimeHost host;
    const auto summary = host.start(make_wp230_runtime_cfg(tmp));
    ARK_CHECK(summary.error.empty());

    auto* lua = host.lua_host();
    ARK_CHECK(lua != nullptr && host.loader() != nullptr);
    auto set_sandbox = [&](ArkSandboxMode m) {
        host.module_registry().events().publish(SandboxChangedEvent{m});
    };

    // 1. Verify C-ABI v1.1 export on ModBus
    ArkModApiExport exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(ARK_PARTNER_API_MOD_ID, ARK_PARTNER_API_NAME,
                                                         ARK_PARTNER_API_VERSION, &exp));
    ARK_CHECK(exp.api_version == ARK_PARTNER_API_VERSION && exp.struct_size == sizeof(ArkPartnerSkillAPI));
    const auto* papi = static_cast<const ArkPartnerSkillAPI*>(exp.api_table);
    ARK_CHECK(papi != nullptr && papi->get_active_world_step_multiplier != nullptr);
    ARK_CHECK(std::fabs(papi->get_active_world_step_multiplier() - 1.0f) < 1e-4f);

    // 2. Register a custom world chapter & map, plus 1x / 2x / 2.5x partner skills
    std::string err;
    lua->set_mod_experimental_apis("mod.wp230b_world", true);
    ARK_CHECK(lua->execute_script("mod.wp230b_world", 10, R"LUA(
        assert(ark.world.register_chapter({ id = "ch1", title = "WP230B Chapter" }))
        assert(ark.world.register_map({
            id = "map1",
            chapter_id = "ch1",
            title = "WP230B Map",
            steps = { { required_steps = 50.0 } }
        }))
    )LUA", &err));

    lua->set_mod_experimental_apis("mod.wp230b_mult", true);
    ARK_CHECK(lua->execute_script("mod.wp230b_mult", 10, R"LUA(
        assert(ark.partners.register_skill({
            id = "sk_1x", name = "1x", description = "Normal", world_step_multiplier = 1.0
        }))
        assert(ark.partners.register_skill({
            id = "sk_2x", name = "2x", description = "Double", world_step_multiplier = 2.0
        }))
        assert(ark.partners.register_skill({
            id = "sk_25x", name = "2.5x", description = "Boost", world_step_multiplier = 2.5
        }))
        assert(ark.partners.register_custom({
            id = "partner_boost", name = "Booster", title = "Fast", skill_id = "sk_25x",
            frag_stat = 80, step_stat = 100, over_stat = 70
        }))
        assert(ark.partners.set_active_skill("sk_2x"))
        -- Standard mode MUST clamp multiplier strictly to 1.0!
        assert(math.abs(ark.partners.get_world_step_multiplier() - 1.0) < 1e-4)
    )LUA", &err));
    ARK_CHECK(std::fabs(papi->get_active_world_step_multiplier() - 1.0f) < 1e-4f);

    // Measure Standard-mode baseline progress with active 2x skill -> must remain 1.0x!
    ARK_CHECK(lua->execute_script("mod.wp230b_world", 10, R"LUA(
        local p_std = ark.world.compute_step({
            map_id = "map1", step_index = 0, song_id = "testify", difficulty = 2,
            score = 9800000, cleared = true, partner_step_stat = 50.0
        })
        assert(p_std ~= nil and p_std > 0)
        _G.__wp230b_base = p_std
    )LUA", &err));

    // 3. Switch to Offline sandbox -> verify 2x, 1x, inactive (1x), custom partner 2.5x!
    set_sandbox(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(std::fabs(papi->get_active_world_step_multiplier() - 2.0f) < 1e-4f);

    ARK_CHECK(lua->execute_script("mod.wp230b_world", 10, R"LUA(
        local base = _G.__wp230b_base
        local args = {
            map_id = "map1", step_index = 0, song_id = "testify", difficulty = 2,
            score = 9800000, cleared = true, partner_step_stat = 50.0
        }
        -- Active 2.0x skill -> exact 2.0x settlement
        assert(math.abs(ark.partners.get_world_step_multiplier() - 2.0) < 1e-4)
        local p_2x = ark.world.compute_step(args)
        assert(math.abs(p_2x - base * 2.0) < 1e-3, string.format("expected %.4f got %.4f", base * 2.0, p_2x))

        -- Switch to 1.0x skill -> exact 1.0x
        assert(ark.partners.set_active_skill("sk_1x"))
        local p_1x = ark.world.compute_step(args)
        assert(math.abs(p_1x - base) < 1e-3)

        -- Inactive skill -> exact 1.0x
        assert(ark.partners.set_active_skill(nil))
        assert(math.abs(ark.partners.get_world_step_multiplier() - 1.0) < 1e-4)
        local p_none = ark.world.compute_step(args)
        assert(math.abs(p_none - base) < 1e-3)

        -- Selected custom partner linked to 2.5x skill -> exact 2.5x
        assert(ark.partners.select_custom("partner_boost"))
        assert(math.abs(ark.partners.get_world_step_multiplier() - 2.5) < 1e-4)
        local p_25x = ark.world.compute_step(args)
        assert(math.abs(p_25x - base * 2.5) < 1e-3)
    )LUA", &err));

    // 4. Unload the owning partner mod -> multiplier & world settlement MUST restore immediately to 1.0x!
    host.module_registry().notify_mod_unload("mod.wp230b_mult");
    ARK_CHECK(std::fabs(papi->get_active_world_step_multiplier() - 1.0f) < 1e-4f);
    ARK_CHECK(lua->execute_script("mod.wp230b_world", 10, R"LUA(
        local base = _G.__wp230b_base
        local p_after = ark.world.compute_step({
            map_id = "map1", step_index = 0, song_id = "testify", difficulty = 2,
            score = 9800000, cleared = true, partner_step_stat = 50.0
        })
        assert(math.abs(p_after - base) < 1e-3)
    )LUA", &err));

    host.shutdown();
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// WP-2.3.0-B Test 5: ArkBind Metadata + Compliant Native Partner Display Bridge & 100% Restoration
// -----------------------------------------------------------------------------
void test_wp230b_compliant_native_display_bridge_and_restoration() {
    // 1. Verify ArkBind compile-time reflection metadata: Partner/SongSelect UI classes present (RO),
    //    and commercial compliance classes (UserData, ScorePolicy, HttpClient) strictly excluded!
    bool has_partner_dlg = false, has_partner_exp = false, has_sel_song = false, has_song_select = false;
    for (const auto& cls : bindings::reflection::kClasses) {
        ARK_CHECK(cls.name != "UserData" && cls.name != "ScorePolicy" &&
                  cls.rtti != "N7cocos2d7network10HttpClientE");
        if (cls.name == "PartnerSelectDialog") {
            has_partner_dlg = true;
            ARK_CHECK(cls.access == bindings::reflection::Access::ReadOnly);
        } else if (cls.name == "PartnerSelectExpandedViewLayer") {
            has_partner_exp = true;
            ARK_CHECK(cls.access == bindings::reflection::Access::ReadOnly);
        } else if (cls.name == "SelectedSongLayer") {
            has_sel_song = true;
            ARK_CHECK(cls.access == bindings::reflection::Access::ReadOnly);
        } else if (cls.name == "SongSelectScene") {
            has_song_select = true;
            ARK_CHECK(cls.access == bindings::reflection::Access::ReadOnly);
        }
    }
    ARK_CHECK(has_partner_dlg && has_partner_exp && has_sel_song && has_song_select);

    // 2. Boot real RuntimeHost + ark_partners_ext + MockNodeOps synthetic PartnerSelectDialog tree
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_wp230b_display";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);

    MockNodeOps* ops_raw = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_wp230_runtime_cfg(tmp, &ops_raw));
    ARK_CHECK(summary.error.empty() && ops_raw != nullptr);

    auto* ui = host.service<CocosBridge>();
    auto* ui_tree = host.service<UiTreeService>();
    auto* lua = host.lua_host();
    ARK_CHECK(ui != nullptr && ui_tree != nullptr && lua != nullptr && host.loader() != nullptr);
    auto set_sandbox = [&](ArkSandboxMode m) {
        host.module_registry().events().publish(SandboxChangedEvent{m});
    };

    ArkModApiExport exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(ARK_PARTNER_API_MOD_ID, ARK_PARTNER_API_NAME,
                                                         ARK_PARTNER_API_VERSION, &exp));
    const auto* papi = static_cast<const ArkPartnerSkillAPI*>(exp.api_table);
    ARK_CHECK(papi != nullptr && papi->get_display_override != nullptr &&
              papi->get_selected_custom_display != nullptr);

    // Build synthetic PartnerSelectDialog with original native label text
    MockNode* dlg = ops_raw->alloc_node("PartnerSelectDialog");
    auto make_lbl = [&](const char* name, const char* text) -> MockNode* {
        MockNode* n = ops_raw->alloc_node(name);
        n->text = text;
        dlg->children.push_back(n);
        dlg->named_children[name] = n;
        n->parent = dlg;
        return n;
    };
    MockNode* n_name  = make_lbl("partner_name", "Hikari");
    MockNode* n_quote = make_lbl("flavor_quote", "Original Quote");
    MockNode* n_skill = make_lbl("skill_description", "Original Skill");
    MockNode* n_frag  = make_lbl("frag_stat", "50");
    MockNode* n_step  = make_lbl("step_stat", "55");
    MockNode* n_over  = make_lbl("over_stat", "60");

    const ArkNodeHandle root_h = ui->register_scene_root(dlg, "PartnerSelectDialog");
    ui_tree->inject_scene_node_ids("PartnerSelectDialog", root_h);
    ARK_CHECK(ui_tree->get_by_id("ark:partner/name", root_h) != kInvalidNodeHandle);
    ARK_CHECK(ui_tree->get_by_id("ark:partner/step", root_h) != kInvalidNodeHandle);

    auto check_original = [&]() {
        ARK_CHECK(n_name->text == "Hikari");
        ARK_CHECK(n_quote->text == "Original Quote");
        ARK_CHECK(n_skill->text == "Original Skill");
        ARK_CHECK(n_frag->text == "50");
        ARK_CHECK(n_step->text == "55");
        ARK_CHECK(n_over->text == "60");
    };

    // 3. Official partner visual override: patches ONLY name/quote; NEVER mutates official 3D stats;
    //    unregister_override restores 100% original text!
    std::string err;
    const std::string root_str = std::to_string(root_h);
    lua->set_mod_experimental_apis("mod.wp230b_disp", true);
    ARK_CHECK(lua->execute_script("mod.wp230b_disp", 10,
        "local root = " + root_str + "\n" + R"LUA(
        assert(ark.partners.register_override(0, {
            display_name = "Hikari (Alt)",
            flavor_quote = "Custom Glass Quote"
        }))
        local d = ark.partners.get_active_display(0)
        assert(d ~= nil and d.valid == true and d.is_custom == false and d.stats_enabled == false)
        assert(d.display_name == "Hikari (Alt)" and d.flavor_quote == "Custom Glass Quote")
        assert(ark.partners.apply_native_display(root, 0) == true)
    )LUA", &err));
    ARK_CHECK(n_name->text == "Hikari (Alt)");
    ARK_CHECK(n_quote->text == "Custom Glass Quote");
    ARK_CHECK(n_skill->text == "Original Skill");
    ARK_CHECK(n_frag->text == "50" && n_step->text == "55" && n_over->text == "60");

    ArkPartnerDisplayInfo cinfo{};
    ARK_CHECK(papi->get_display_override(0, &cinfo));
    ARK_CHECK(cinfo.valid == 1 && cinfo.is_custom == 0 && cinfo.stats_enabled == 0);
    ARK_CHECK(std::string_view(cinfo.display_name) == "Hikari (Alt)");

    ARK_CHECK(lua->execute_script("mod.wp230b_disp", 10, R"LUA(
        assert(ark.partners.unregister_override(0))
    )LUA", &err));
    check_original();

    // 4. Custom partner in Standard mode: display_name/quote/skill applied, 3D stats strictly disabled!
    ARK_CHECK(lua->execute_script("mod.wp230b_disp", 10,
        "local root = " + root_str + "\n" + R"LUA(
        assert(ark.partners.register_custom({
            id = "aurora",
            name = "Aurora",
            title = "Starlight Weaver",
            skill_description = "Offline Double Steps",
            frag_stat = 92.0,
            step_stat = 118.5,
            over_stat = 84.0
        }))
        assert(ark.partners.select_custom("aurora"))
        local d_std = ark.partners.get_active_display()
        assert(d_std ~= nil and d_std.is_custom == true and d_std.stats_enabled == false)
        assert(d_std.frag_stat == 0 and d_std.step_stat == 0 and d_std.over_stat == 0)
        assert(ark.partners.apply_native_display(root) == true)
    )LUA", &err));
    ARK_CHECK(n_name->text == "Aurora");
    ARK_CHECK(n_quote->text == "Starlight Weaver");
    ARK_CHECK(n_skill->text == "Offline Double Steps");
    ARK_CHECK(n_frag->text == "50" && n_step->text == "55" && n_over->text == "60");

    // 5. Switch to Offline sandbox -> custom 3D stats enabled & applied to native labels!
    set_sandbox(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(papi->get_selected_custom_display(&cinfo));
    ARK_CHECK(cinfo.valid == 1 && cinfo.is_custom == 1 && cinfo.stats_enabled == 1);
    ARK_CHECK(std::fabs(cinfo.frag_stat - 92.0f) < 1e-4f);
    ARK_CHECK(std::fabs(cinfo.step_stat - 118.5f) < 1e-4f);
    ARK_CHECK(std::fabs(cinfo.over_stat - 84.0f) < 1e-4f);

    ARK_CHECK(lua->execute_script("mod.wp230b_disp", 10,
        "assert(ark.partners.apply_native_display(" + root_str + ") == true)", &err));
    ARK_CHECK(n_name->text == "Aurora");
    ARK_CHECK(n_quote->text == "Starlight Weaver");
    ARK_CHECK(n_skill->text == "Offline Double Steps");
    ARK_CHECK(n_frag->text == "92");
    ARK_CHECK(n_step->text == "118.5");
    ARK_CHECK(n_over->text == "84");

    // 6. Leaving Offline sandbox immediately restores 100% original text!
    set_sandbox(ARK_SANDBOX_STANDARD);
    check_original();

    // 7. Re-enter Offline sandbox, re-apply, then unload mod -> 100% original text restored automatically!
    set_sandbox(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(lua->execute_script("mod.wp230b_disp", 10,
        "assert(ark.partners.apply_native_display(" + root_str + ") == true)", &err));
    ARK_CHECK(n_frag->text == "92" && n_step->text == "118.5");
    host.module_registry().notify_mod_unload("mod.wp230b_disp");
    check_original();
    ARK_CHECK(!papi->get_selected_custom_display(&cinfo));

    host.shutdown();
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// WP-2.3.0-C Test 6: Mobile Texture/Atlas VRAM Accounting, LRU Eviction & Auto-GC
// -----------------------------------------------------------------------------
void test_wp230c_texture_vram_governance_lru_and_auto_gc() {
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_wp230c_tex_vram";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mod.atlas_test" / "atlases", ec);

    // Write a valid spritesheets.json declaring one 512x512 atlas (= 1,048,576 B RGBA8888) with 2 frames
    {
        std::ofstream ofs(tmp / "mod.atlas_test" / "atlases" / "spritesheets.json");
        ofs << R"({
            "atlases": [{
                "virtual_plist": "mod.atlas_test/atlases/ui.plist",
                "virtual_texture": "mod.atlas_test/atlases/ui.png",
                "width": 512,
                "height": 512,
                "frames": {
                    "icon_a.png": { "frame": [0, 0, 128, 128] },
                    "icon_b.png": { "frame": [128, 0, 128, 128] }
                }
            }]
        })";
    }

    auto ops = std::make_unique<MockNodeOps>();
    auto* ops_raw = ops.get();
    CocosBridge ui(std::move(ops));
    UiTreeService ui_tree(&ui);
    DummyBinaryImage img;
    RttiResolver rtti(img);
    ModBus bus;
    (void)ui_tree.bind_host(img, rtti, &bus);

    int native_purge_calls = 0;
    ui.set_texture_purge_callback([&]() -> bool {
        ++native_purge_calls;
        return true;
    });

    MockNode* scene1 = ops_raw->alloc_node("MainMenuScene");
    const ArkNodeHandle root1 = ui.register_scene_root(scene1, "MainMenuScene");

    // 1. Pre-register 512x512 atlas -> 1 MiB tracked, 0 active refs, 1 atlas
    ARK_CHECK(ui.register_mod_spritesheets("mod.atlas_test", tmp.generic_string()) == 2);
    {
        const auto st = ui.get_texture_memory_stats("mod.atlas_test");
        ARK_CHECK(st.total_bytes == 512ull * 512ull * 4ull);
        ARK_CHECK(st.texture_count == 1 && st.atlas_count == 1 && st.active_ref_textures == 0);
    }

    // 2. Spawn 2 sprites referencing the same atlas -> ZERO VRAM double-counting, active_ref_textures == 1!
    const ArkNodeHandle sp_a1 = ui.create_sprite("mod.atlas_test", root1, "icon_a.png", 1);
    const ArkNodeHandle sp_a2 = ui.create_sprite("mod.atlas_test", root1, "icon_b.png", 2);
    ARK_CHECK(sp_a1 != kInvalidNodeHandle && sp_a2 != kInvalidNodeHandle);
    {
        const auto st = ui.get_texture_memory_stats("mod.atlas_test");
        ARK_CHECK(st.total_bytes == 512ull * 512ull * 4ull);
        ARK_CHECK(st.texture_count == 1 && st.atlas_count == 1 && st.active_ref_textures == 1);
    }

    // 3. Create two standalone sprites (MockNodeOps default sprite size is 128x64 -> 32,768 B; override via MockNode size)
    const ArkNodeHandle sp_s1 = ui.create_sprite("mod.sprite_a", root1, "mod.sprite_a/bg_1.png", 3);
    const ArkNodeHandle sp_s2 = ui.create_sprite("mod.sprite_b", root1, "mod.sprite_b/bg_2.png", 4);
    ARK_CHECK(sp_s1 != kInvalidNodeHandle && sp_s2 != kInvalidNodeHandle);

    // Verify C-ABI ArkUiTreeAPI v1.5 texture memory methods
    ArkModApiExport exp{};
    ARK_CHECK(bus.import_native_api(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                    ARK_UI_TREE_API_VERSION, &exp));
    ARK_CHECK(exp.struct_size == sizeof(ArkUiTreeAPI));
    const auto* uapi = static_cast<const ArkUiTreeAPI*>(exp.api_table);
    ARK_CHECK(uapi != nullptr && uapi->get_texture_memory_stats != nullptr &&
              uapi->set_texture_memory_budget != nullptr && uapi->purge_unused_textures != nullptr);

    ArkUiTextureMemoryStats cst{};
    ARK_CHECK(uapi->get_texture_memory_stats(nullptr, &cst));
    ARK_CHECK(cst.texture_count == 3 && cst.atlas_count == 1 && cst.active_ref_textures == 3);
    const uint64_t bytes_all_three = cst.total_bytes;
    ARK_CHECK(bytes_all_three > 512ull * 512ull * 4ull);

    // 4. Remove sp_s1 (ref drops to 0), then lower soft budget just below bytes_all_three -> LRU evicts mod.sprite_a!
    ARK_CHECK(ui.remove_node(sp_s1));
    const int purges_before_lru = native_purge_calls;
    TestLuaBindings sb;
    sb.ui = &ui;
    sb.ui_tree = &ui_tree;
    TestLuaHost lua(sb);
    std::string err;
    const uint64_t tight_budget = bytes_all_three - 1024ull;
    ARK_CHECK(lua.execute_script("mod.vram_ctl", 10,
        "assert(ark.ui.set_texture_memory_budget(" + std::to_string(tight_budget) + ") == true)\n" + R"LUA(
        local st = ark.ui.get_texture_stats()
        assert(st.texture_count == 2)
        assert(st.evictions >= 1)
        assert(st.gc_runs >= 1)
        assert(#st.per_mod == 2)
        local ma = ark.ui.get_texture_stats("mod.sprite_a")
        assert(ma.texture_count == 0 and ma.total_bytes == 0)
    )LUA", &err));
    ARK_CHECK(native_purge_calls > purges_before_lru);

    // 5. Scene exit (`cleanup_scene`) MUST reclaim unreferenced textures and fire native purge callback!
    const int purges_before_scene = native_purge_calls;
    ARK_CHECK(ui.cleanup_scene(scene1) > 0);
    ARK_CHECK(native_purge_calls > purges_before_scene);
    {
        const auto st = ui.get_texture_memory_stats();
        ARK_CHECK(st.texture_count == 0 && st.total_bytes == 0 && st.active_ref_textures == 0);
    }

    // 6. Mod unload (`remove_nodes_for_mod`) MUST drop mod textures to 0 and fire native purge!
    MockNode* scene2 = ops_raw->alloc_node("SongSelectScene");
    const ArkNodeHandle root2 = ui.register_scene_root(scene2, "SongSelectScene");
    ARK_CHECK(ui.create_sprite("mod.unload_tex", root2, "mod.unload_tex/banner.png", 1) != kInvalidNodeHandle);
    ARK_CHECK(ui.get_texture_memory_stats("mod.unload_tex").texture_count == 1);
    const int purges_before_unload = native_purge_calls;
    ARK_CHECK(ui.remove_nodes_for_mod("mod.unload_tex") == 1);
    ARK_CHECK(native_purge_calls > purges_before_unload);
    ARK_CHECK(ui.get_texture_memory_stats("mod.unload_tex").texture_count == 0);

    // Explicit Lua purge_unused_textures call succeeds and triggers purge callback
    const int purges_before_explicit = native_purge_calls;
    ARK_CHECK(lua.execute_script("mod.vram_ctl", 10, R"LUA(
        local evicted = ark.ui.purge_unused_textures()
        assert(type(evicted) == "number" and evicted >= 0)
    )LUA", &err));
    ARK_CHECK(native_purge_calls > purges_before_explicit);

    ui_tree.unbind();
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// WP-2.3.0-C Test 7: 120Hz (> 2.0 ms) Frame Budget Overrun Counter, TraceMarker & Perf HUD
// -----------------------------------------------------------------------------
void test_wp230c_120hz_frame_budget_overrun_trace_and_perf_hud() {
    struct RecordingTraceSink final : public core::ITraceSink {
        std::vector<std::string> sections;
        bool is_enabled() const noexcept override { return true; }
        void begin_section(const char* name) noexcept override {
            if (name) sections.emplace_back(name);
        }
        void end_section() noexcept override {}
    } sink;

    core::TraceMarker::ScopedSinkGuard guard(&sink);

    auto ops = std::make_unique<MockNodeOps>();
    CocosBridge ui(std::move(ops));
    TestLuaBindings sb;
    sb.ui = &ui;
    TestLuaHost lua(sb);
    std::string err;

    static constexpr LuaFunctionSpec test_functions[] = {
        {.name = "wait_over_budget", .fn = +[](lua_State*) -> int {
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            return 0;
        }, .thread = LuaThreadAffinity::Any},
    };
    lua.register_namespace({"frame_budget_test", test_functions, std::size(test_functions)});

    // Exercise a deliberate wall-clock overrun without relying on Lua instruction throughput.
    ARK_CHECK(lua.execute_script("mod.fast_120hz", 10, R"LUA(
        local ticks = 0
        ark.events.on_frame(function(dt)
            ticks = ticks + 1
        end)
    )LUA", &err));

    ARK_CHECK(lua.execute_script("mod.slow_120hz", 10, R"LUA(
        ark.events.on_frame(function(dt)
            ark.frame_budget_test.wait_over_budget()
        end)
    )LUA", &err));

    lua.dispatch_frame(1.0f / 120.0f);

    const auto fast_m = lua.mod_metrics("mod.fast_120hz");
    const auto slow_m = lua.mod_metrics("mod.slow_120hz");
    ARK_CHECK(fast_m.has_value() && fast_m->frame_callback_count == 1);
    ARK_CHECK(fast_m->frame_budget_overruns ==
              (fast_m->last_frame_time_us > ModResourceMetrics::kFrameBudgetWarnUs ? 1u : 0u));
    ARK_CHECK(slow_m.has_value() && slow_m->frame_budget_overruns >= 1 &&
              slow_m->max_frame_time_us > ModResourceMetrics::kFrameBudgetWarnUs &&
              slow_m->last_frame_time_us > ModResourceMetrics::kFrameBudgetWarnUs);

    bool found_overrun_trace = false;
    for (const auto& s : sink.sections) {
        if (s == "ark.perf.frame_budget_overrun:mod.slow_120hz") {
            found_overrun_trace = true;
            break;
        }
    }
    ARK_CHECK(found_overrun_trace);

    // Verify Lua `ark.manager.mod_metrics()` exposes the new 120Hz budget fields
    ARK_CHECK(lua.execute_script("mod.metrics_reader", 10, R"LUA(
        local ms = ark.manager.mod_metrics("mod.slow_120hz")
        assert(ms ~= nil)
        assert(ms.frame_budget_overruns >= 1)
        assert(ms.last_frame_time_us > 2000)
        assert(ms.max_frame_time_us > 2000)
    )LUA", &err));

    // 2. Verify built-in ark.mod_manager boots with ui/perf_monitor.lua and toggles the HUD cleanly
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_wp230c_perf_hud";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);

    MockNodeOps* hud_ops = nullptr;
    RuntimeHostConfig cfg = make_wp230_runtime_cfg(tmp, &hud_ops);
    cfg.auto_provision_builtin_manager = true;
    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && hud_ops != nullptr);

    auto* host_ui = host.service<CocosBridge>();
    auto* host_tree = host.service<UiTreeService>();
    auto* host_lua = host.lua_host();
    ARK_CHECK(host_ui != nullptr && host_tree != nullptr && host_lua != nullptr);

    MockNode* menu = hud_ops->alloc_node("MainMenuScene");
    const ArkNodeHandle menu_root = host_ui->register_scene_root(menu, "MainMenuScene");
    host_ui->on_scene_entered(menu, menu_root, "MainMenuScene");

    // Load ui.perf_monitor inside ark.mod_manager's sandbox and exercise start -> tick -> refresh -> destroy!
    ARK_CHECK(host_lua->execute_script("ark.mod_manager", 10, R"LUA(
        local pm = require("ui.perf_monitor")
        assert(pm.is_active() == false)
        local ok, perr = pm.start()
        assert(ok == true, tostring(perr))
        assert(pm.is_active() == true)
        pm.tick(0.30)
        assert(ark.ui.get_by_id("ark:perf-monitor/overlay", 0) ~= 0)
        pm.destroy()
        assert(pm.is_active() == false)
    )LUA", &err));

    host.shutdown();
    fs::remove_all(tmp, ec);
}

} // namespace

ARK_REGISTER_TEST(wp230, test_wp230a_eligibility_and_preview_transactions);
ARK_REGISTER_TEST(wp230, test_wp230a_strict_ab_cutoff_6k_and_low_fps_gate);
ARK_REGISTER_TEST(wp230, test_wp230a_arc_reset_preview_replay_seek_and_hit_sfx);
ARK_REGISTER_TEST(wp230, test_wp230a_rate_250x_dual_pitch_dsp_and_stage2_rollback);
ARK_REGISTER_TEST(wp230, test_clock_sampling_and_policy_lifecycle);
ARK_REGISTER_TEST(wp230, test_wp230b_partner_world_step_multiplier_contract);
ARK_REGISTER_TEST(wp230, test_wp230b_compliant_native_display_bridge_and_restoration);
ARK_REGISTER_TEST(wp230, test_wp230c_texture_vram_governance_lru_and_auto_gc);
ARK_REGISTER_TEST(wp230, test_wp230c_120hz_frame_budget_overrun_trace_and_perf_hud);

} // namespace ark::tests
