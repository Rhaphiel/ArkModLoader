#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "history_service/history_service.hpp"
#include "sandbox_service/isolation_port.hpp"

#include <algorithm>
#include <climits>
#include <cstdint>

namespace ark::runtime {

namespace {

const char* native_clear_type_to_lamp_name(int32_t clear_type, int32_t score) noexcept {
    switch (clear_type) {
        case 3: return "pure_memory";
        case 2: return "full_recall";
        case 5: return "hard_clear";
        case 1: return "normal_clear";
        case 4: return "easy_clear";
        case 0: return "track_lost";
        default: break;
    }
    if (score >= 10000000) return "pure_memory";
    if (score > 0) return "none";
    return "none";
}

} // namespace

int lua_history_list_native_bests(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* iso = host ? host->service<ISandboxIsolationPort>() : nullptr;
    if (!iso) {
        lua_newtable(L);
        return 1;
    }
    const auto rows = iso->read_native_local_scores();
    lua_createtable(L, static_cast<int>(rows.size()), 0);
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        const std::string grade = HistoryService::compute_grade(r.score);
        const char* lamp = native_clear_type_to_lamp_name(r.clear_type, r.score);
        lua_createtable(L, 0, 12);
        lua_pushlstring(L, r.song_id.data(), r.song_id.size());
        lua_setfield(L, -2, "song_id");
        lua_pushinteger(L, static_cast<lua_Integer>(r.difficulty));
        lua_setfield(L, -2, "difficulty");
        lua_pushinteger(L, static_cast<lua_Integer>(r.score));
        lua_setfield(L, -2, "best_score");
        lua_pushinteger(L, static_cast<lua_Integer>(r.score));
        lua_setfield(L, -2, "score");
        lua_pushinteger(L, static_cast<lua_Integer>(r.clear_type));
        lua_setfield(L, -2, "clear_type");
        lua_pushstring(L, lamp);
        lua_setfield(L, -2, "best_lamp");
        lua_pushlstring(L, grade.data(), grade.size());
        lua_setfield(L, -2, "best_grade");
        lua_pushinteger(L, static_cast<lua_Integer>(r.max_pure));
        lua_setfield(L, -2, "max_pure");
        lua_pushinteger(L, static_cast<lua_Integer>(r.pure));
        lua_setfield(L, -2, "pure");
        lua_pushinteger(L, static_cast<lua_Integer>(r.far));
        lua_setfield(L, -2, "far");
        lua_pushinteger(L, static_cast<lua_Integer>(r.lost));
        lua_setfield(L, -2, "lost");
        lua_pushinteger(L, static_cast<lua_Integer>(r.date));
        lua_setfield(L, -2, "updated_epoch");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

#include "generated/idl_history_lua_bind.generated.hpp"

namespace lua_bind {

void push_completed_run_table(lua_State* L, const CompletedRunRecord& r) {
    encode_completed_run(L, r);
}

void register_history(ILuaBindingRegistrar& reg) {
    idl_register_history(reg);
}

void register_profile(ILuaBindingRegistrar& reg) {
    idl_register_profile(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
