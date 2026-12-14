-- =============================================================================
-- ArkModLoader 3.1.0 Automated Emulator & Device Test Suite Orchestrator
-- =============================================================================
-- Emits structured log lines parsed by tools/run_emulator_test_suite.py:
--   ARK_EMU_TEST|PASS|<phase>|<case>|<detail>
--   ARK_EMU_TEST|FAIL|<phase>|<case>|<detail>
--   ARK_EMU_TEST|SKIP|<phase>|<case>|<reason>
--   ARK_EMU_TEST|PHASE_DONE|<phase>|passed=<p>|failed=<f>|skipped=<s>
--   ARK_EMU_TEST|SUMMARY|passed=<p>|failed=<f>|skipped=<s>
--
-- Also persists JSON report to:
--   1. ark.storage ("last_report")
--   2. <mod_data>/files/last_emulator_report.json (via ark.storage.write_file)
-- And registers Mod Settings actions for interactive SAF / iOS Files directory
-- picker verification on emulator/device.
-- =============================================================================

local AUTO_LAUNCH_GAMEPLAY = false
local CUSTOM_EXPORT_DIR = ""

local suite_core_and_parser = require("suites.suite_core_and_parser")
local suite_catalog_and_data = require("suites.suite_catalog_and_data")
local suite_resources_and_export = require("suites.suite_resources_and_export")
local suite_live_scenes = require("suites.suite_live_scenes")

local SKIP_PREFIX = "__ARK_SKIP__:"

local report = {
    suite = "ark.sdk_310_emulator_test",
    version = ark.get_version and ark.get_version() or "unknown",
    build_id = ark.get_build_id and ark.get_build_id() or "",
    sandbox = ark.get_sandbox_mode and ark.get_sandbox_mode() or "",
    platform = (ark.registry and ark.registry.host_profile and (ark.registry.host_profile() or {}).platform) or "unknown",
    phases = {},
    totals = { passed = 0, failed = 0, skipped = 0 },
}

local function sanitize(s)
    s = tostring(s or "")
    s = s:gsub("[\r\n|]", " ")
    if #s > 220 then s = s:sub(1, 220) .. "..." end
    return s
end

local function skip(reason)
    error(SKIP_PREFIX .. tostring(reason or "not available"), 0)
end

local function persist_report()
    pcall(function()
        if not (ark.json and ark.json.encode) then return end
        local encoded = ark.json.encode(report)
        if type(encoded) ~= "string" then return end
        if ark.storage and ark.storage.set then
            ark.storage.set("last_report", encoded)
            if ark.storage.save then ark.storage.save() end
        end
        if ark.storage and ark.storage.write_file then
            ark.storage.write_file("last_emulator_report.json", encoded)
        end
    end)
end

local function run_phase(phase_name, cases)
    if report.phases[phase_name] then return report.phases[phase_name] end
    local pr = { passed = 0, failed = 0, skipped = 0, cases = {} }
    for _, c in ipairs(cases) do
        local ok, res = pcall(c.fn)
        if ok then
            pr.passed = pr.passed + 1
            report.totals.passed = report.totals.passed + 1
            local d = sanitize(res or "ok")
            pr.cases[c.name] = { status = "PASS", detail = d }
            ark.log(string.format("ARK_EMU_TEST|PASS|%s|%s|%s", phase_name, c.name, d))
        else
            local msg = tostring(res or "unknown error")
            local skip_pos = msg:find(SKIP_PREFIX, 1, true)
            if skip_pos then
                local reason = sanitize(msg:sub(skip_pos + #SKIP_PREFIX))
                pr.skipped = pr.skipped + 1
                report.totals.skipped = report.totals.skipped + 1
                pr.cases[c.name] = { status = "SKIP", detail = reason }
                ark.log(string.format("ARK_EMU_TEST|SKIP|%s|%s|%s", phase_name, c.name, reason))
            else
                local d = sanitize(msg)
                pr.failed = pr.failed + 1
                report.totals.failed = report.totals.failed + 1
                pr.cases[c.name] = { status = "FAIL", detail = d }
                ark.log("warn", string.format("ARK_EMU_TEST|FAIL|%s|%s|%s", phase_name, c.name, d))
            end
        end
    end
    report.phases[phase_name] = pr
    ark.log(string.format("ARK_EMU_TEST|PHASE_DONE|%s|passed=%d|failed=%d|skipped=%d",
        phase_name, pr.passed, pr.failed, pr.skipped))
    ark.log(string.format("ARK_EMU_TEST|SUMMARY|passed=%d|failed=%d|skipped=%d",
        report.totals.passed, report.totals.failed, report.totals.skipped))
    persist_report()
    return pr
end

local env = {
    skip = skip,
    run_phase = run_phase,
    report = report,
    custom_export_dir = CUSTOM_EXPORT_DIR,
    auto_launch_gameplay = AUTO_LAUNCH_GAMEPLAY,
}

-- Register manual emulator verification actions in Mod Settings (for interactive SAF / iOS Files testing)
pcall(function()
    if ark.settings and ark.settings.add_category and ark.settings.add_action then
        ark.settings.add_category("emu_test", "3.1.0 自动化测试", 95)
        ark.settings.add_action(
            "ark.sdk_310_emulator_test.pick_export", "emu_test",
            "测试自选目录日志导出",
            "触发 ark.diagnostics.export_logs_to_picked_dir()，在 Android SAF / iOS 文件面板中选择导出目录。",
            "选择目录导出",
            function()
                if ark.diagnostics and ark.diagnostics.export_logs_to_picked_dir then
                    local ok, note = ark.diagnostics.export_logs_to_picked_dir()
                    ark.log(string.format("ARK_EMU_TEST|INFO|interactive|diag_picker|ok=%s note=%s",
                        tostring(ok), sanitize(note)))
                elseif ark.platform and ark.platform.show_toast then
                    ark.platform.show_toast("ark.diagnostics 拓展未加载", "short")
                end
            end)
        ark.settings.add_action(
            "ark.sdk_310_emulator_test.export_report", "emu_test",
            "导出测试报告到自选目录",
            "通过 ark.platform.export_file_to_directory 将 JSON 报告导出到外部目录。",
            "导出报告",
            function()
                persist_report()
                local data_dir = ark.storage and ark.storage.data_dir and ark.storage.data_dir() or ""
                if data_dir ~= "" and ark.platform and ark.platform.export_file_to_directory then
                    local src = data_dir .. "/last_emulator_report.json"
                    ark.platform.export_file_to_directory(
                        src, "ark_emulator_test_report.json", "application/json",
                        function(ok, loc, err)
                            local msg = ok and ("报告已导出至: " .. tostring(loc))
                                or ("导出未完成: " .. tostring(err))
                            ark.log("ARK_EMU_TEST|INFO|interactive|report_export|" .. sanitize(msg))
                            if ark.platform.show_toast then ark.platform.show_toast(msg, "long") end
                        end)
                end
            end)
    end
end)

-- Execute Phase 1 (Boot / non-GL suites) immediately
local boot_cases = {}
local function append_cases(dst, src)
    for _, c in ipairs(src) do dst[#dst + 1] = c end
end
append_cases(boot_cases, suite_core_and_parser.build_boot_cases(env))
append_cases(boot_cases, suite_catalog_and_data.build_boot_cases(env))
append_cases(boot_cases, suite_resources_and_export.build_boot_cases(env))

run_phase("boot", boot_cases)

-- Wire live GL / Scene / Frame phases
suite_live_scenes.register(env)
