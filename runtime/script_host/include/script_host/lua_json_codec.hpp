#pragma once

#include <cstddef>
#include <string>

#include "data/json.hpp"

struct lua_State;

namespace ark::runtime::lua_bind {

inline constexpr size_t kMaxJsonBytes = 8 * 1024 * 1024;
// A nested JSON object keeps both its table and its current key on the Lua stack.
inline constexpr int kJsonDecodeStackSlots = 2 * 64 + 8;
void push_json(lua_State* L, const json::JsonVal& value, bool null_as_nil = false);
json::JsonVal lua_to_json(lua_State* L, int index, int depth = 0);
bool encode_json(lua_State* L, int index, std::string& output);
void initialize_json_array_tag(lua_State* L);

} // namespace ark::runtime::lua_bind
