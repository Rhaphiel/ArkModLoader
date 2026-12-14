-- ArkModLoader Embedded Standard Library (`ark_stdlib`)
-- Read-only pure Lua 5.4 module index loaded directly from the runtime binary.

local M = {
    version = "2.3.0",
    modules = {
        "event_helpers",
        "text_edits",
        "data",
        "parser_kit",
        "layout_presets",
        "ui_components",
        "theme_kit",
        "practice_kit",
    },
}

function M.load(name)
    if type(name) ~= "string" or name == "" then
        return nil, "invalid stdlib module name"
    end
    return require("ark_stdlib." .. name)
end

return M
