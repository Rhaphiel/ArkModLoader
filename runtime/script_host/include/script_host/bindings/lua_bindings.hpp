#pragma once

#include <string_view>

struct lua_State;

namespace ark::runtime {

class ILuaBindingRegistrar;
struct AffDocument;
struct AffSourceMap;
struct AffEvent;
struct CatalogPack;
struct CatalogSong;
struct GameplayTelemetry;
struct LiveGameplayState;
struct NoteHitbox;
struct CompletedRunRecord;

namespace lua_bind {

// Declarative modular registrars — each runtime module calls its own registrar
// inside `IRuntimeModule::register_lua(ILuaBindingRegistrar&)`.
void register_root(ILuaBindingRegistrar& reg);
void register_wasm(ILuaBindingRegistrar& reg);
void register_vfs(ILuaBindingRegistrar& reg);
void register_charts(ILuaBindingRegistrar& reg);
void register_anomaly(ILuaBindingRegistrar& reg);
void register_ui(ILuaBindingRegistrar& reg);
void register_fx(ILuaBindingRegistrar& reg);
void register_settings(ILuaBindingRegistrar& reg);
void register_audio(ILuaBindingRegistrar& reg);
void register_game(ILuaBindingRegistrar& reg);
void register_scenes(ILuaBindingRegistrar& reg);
void register_storage(ILuaBindingRegistrar& reg);
void register_notes(ILuaBindingRegistrar& reg);
void register_catalog(ILuaBindingRegistrar& reg);
void register_aff(ILuaBindingRegistrar& reg);
void register_unlocks(ILuaBindingRegistrar& reg);
void register_parser(ILuaBindingRegistrar& reg);
void register_object(ILuaBindingRegistrar& reg);
void register_song_select(ILuaBindingRegistrar& reg);
void register_play(ILuaBindingRegistrar& reg);
void register_history(ILuaBindingRegistrar& reg);
void register_profile(ILuaBindingRegistrar& reg);
void register_results(ILuaBindingRegistrar& reg);
void register_net(ILuaBindingRegistrar& reg);
void register_events(ILuaBindingRegistrar& reg);
void register_registry(ILuaBindingRegistrar& reg);
void register_hooks(ILuaBindingRegistrar& reg);
void register_ipc(ILuaBindingRegistrar& reg);
void register_manager(ILuaBindingRegistrar& reg);
void register_chart_pipeline(ILuaBindingRegistrar& reg);
void register_input_pipeline(ILuaBindingRegistrar& reg);
void register_gfx(ILuaBindingRegistrar& reg);
void register_i18n(ILuaBindingRegistrar& reg);
void register_theme(ILuaBindingRegistrar& reg);
void register_platform(ILuaBindingRegistrar& reg);
void register_json(ILuaBindingRegistrar& reg);
void register_import_assets(ILuaBindingRegistrar& reg);
void register_song_assets(ILuaBindingRegistrar& reg);
void register_ui_extensions(ILuaBindingRegistrar& reg);
void register_pause_ui(ILuaBindingRegistrar& reg);
void register_reflect(ILuaBindingRegistrar& reg);
void register_webview(ILuaBindingRegistrar& reg);

// Convenience helper for standalone unit tests that omit RuntimeHost startup.
void register_kernel_bindings(ILuaBindingRegistrar& reg);

std::string_view scene_api_name(std::string_view native_name);
void push_telemetry_table(lua_State* L, const GameplayTelemetry& stats);
void push_live_game_state(lua_State* L, const LiveGameplayState& state);
void push_note_hitbox(lua_State* L, const NoteHitbox& box);

void push_completed_run_table(lua_State* L, const CompletedRunRecord& run);
void push_pack_table(lua_State* L, const CatalogPack& pack);
void push_song_table(lua_State* L, const CatalogSong& song);
void push_aff_document(lua_State* L, const AffDocument& doc, const AffSourceMap* source = nullptr);
AffEvent parse_aff_event(lua_State* L, int idx);

} // namespace lua_bind
} // namespace ark::runtime
