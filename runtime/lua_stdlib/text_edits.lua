-- Apply byte ranges against one immutable source, without normalizing untouched bytes.
local M = {}

--- A range uses Lua's inclusive string.sub coordinates. last = first - 1 inserts.
--- Each edit accepts {first, last, text, expected?} as named fields, or a
--- range object with source_start and source_end in the named field "range".
function M.apply(source, edits)
    if type(source) ~= "string" or type(edits) ~= "table" then
        return nil, "expected a source string and an array of edits"
    end
    local ordered, count = {}, 0
    for index, edit in pairs(edits) do
        if math.type(index) ~= "integer" or index < 1 or type(edit) ~= "table" then
            return nil, "expected an array of edits"
        end
        local first, last = edit.first, edit.last
        if edit.range ~= nil then
            if type(edit.range) ~= "table" then return nil, "invalid range", index end
            first, last = edit.range.source_start, edit.range.source_end
        end
        if math.type(first) ~= "integer" or math.type(last) ~= "integer"
            or first < 1 or first > #source + 1 or last < first - 1 or last > #source then
            return nil, "invalid byte range", index
        end
        if type(edit.text) ~= "string" then return nil, "expected replacement text", index end
        if edit.expected ~= nil and source:sub(first, last) ~= edit.expected then
            return nil, "source mismatch", index
        end
        count = count + 1
        ordered[count] = {first = first, last = last, text = edit.text, index = index}
    end
    for _, edit in ipairs(ordered) do
        if edit.index > count then return nil, "sparse edit array" end
    end
    table.sort(ordered, function(a, b) return a.first < b.first end)
    local parts, cursor, previous = {}, 1, 0
    for _, edit in ipairs(ordered) do
        if edit.first < cursor or edit.first == previous then
            return nil, "overlapping edits", edit.index
        end
        parts[#parts + 1] = source:sub(cursor, edit.first - 1)
        parts[#parts + 1] = edit.text
        cursor, previous = edit.last + 1, edit.first
    end
    parts[#parts + 1] = source:sub(cursor)
    return table.concat(parts)
end

return M
