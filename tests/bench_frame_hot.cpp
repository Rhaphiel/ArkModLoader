#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/mod_bus.hpp"
#include "ark/core/trace_marker.hpp"
#include "extensions/first_party_extensions.hpp"
#include "host/generated/ark_events.generated.hpp"
#include "host/runtime_host.hpp"
#include "host/typed_event_bus.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

class SilentLogger final : public ark::core::ILogger {
public:
    void log(ArkLogLevel /*level*/, std::string_view /*tag*/, std::string_view /*msg*/) override {}
};

class CountingTraceSink final : public ark::core::ITraceSink {
public:
    bool enabled = true;
    uint64_t begins = 0;
    uint64_t ends = 0;

    bool is_enabled() const noexcept override { return enabled; }
    void begin_section(const char* /*name*/) noexcept override { ++begins; }
    void end_section() noexcept override { ++ends; }
};

struct BenchStats {
    std::string name;
    size_t iters = 0;
    double mean_ns = 0.0;
    double p50_ns = 0.0;
    double p95_ns = 0.0;
    double p99_ns = 0.0;
    double ops_per_sec = 0.0;
};

template <typename Fn>
BenchStats run_bench(std::string name, size_t warmup, size_t iters, Fn&& fn) {
    for (size_t i = 0; i < warmup; ++i) {
        fn();
    }

    // Batch small fast calls when total latency would approach steady_clock granularity,
    // while still capturing per-iteration percentile samples via fixed sample buckets.
    constexpr size_t kSamples = 1000;
    const size_t batch = std::max<size_t>(1, iters / kSamples);
    const size_t buckets = std::max<size_t>(1, iters / batch);
    std::vector<double> per_op_ns;
    per_op_ns.reserve(buckets);

    uint64_t total_ns = 0;
    size_t executed = 0;
    for (size_t b = 0; b < buckets; ++b) {
        const auto t0 = Clock::now();
        for (size_t k = 0; k < batch; ++k) {
            fn();
        }
        const auto t1 = Clock::now();
        const auto dt = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        total_ns += dt;
        executed += batch;
        per_op_ns.push_back(static_cast<double>(dt) / static_cast<double>(batch));
    }

    std::sort(per_op_ns.begin(), per_op_ns.end());
    auto pct = [&](double q) -> double {
        if (per_op_ns.empty()) return 0.0;
        const size_t idx = std::min(per_op_ns.size() - 1,
                                    static_cast<size_t>(q * static_cast<double>(per_op_ns.size() - 1)));
        return per_op_ns[idx];
    };

    BenchStats st;
    st.name = std::move(name);
    st.iters = executed;
    st.mean_ns = executed > 0 ? (static_cast<double>(total_ns) / static_cast<double>(executed)) : 0.0;
    st.p50_ns = pct(0.50);
    st.p95_ns = pct(0.95);
    st.p99_ns = pct(0.99);
    st.ops_per_sec = (st.mean_ns > 0.0) ? (1e9 / st.mean_ns) : 0.0;
    return st;
}

void print_table(const std::vector<BenchStats>& rows) {
    std::cout << "\n=== ArkModLoader frame_hot Microbenchmarks ===\n\n";
    std::cout << "| Benchmark | Iters | Mean (ns) | p50 (ns) | p95 (ns) | p99 (ns) | Ops/sec |\n";
    std::cout << "| :--- | ---: | ---: | ---: | ---: | ---: | ---: |\n";
    std::cout << std::fixed << std::setprecision(1);
    for (const auto& r : rows) {
        std::cout << "| `" << r.name << "` | " << r.iters << " | " << r.mean_ns << " | "
                  << r.p50_ns << " | " << r.p95_ns << " | " << r.p99_ns << " | "
                  << std::setprecision(0) << r.ops_per_sec << std::setprecision(1) << " |\n";
    }
    std::cout << "\n";
}

struct DummyBinaryFramePayload {
    uint32_t struct_size = sizeof(DummyBinaryFramePayload);
    int32_t song_time_ms = 12345;
    float dt = 1.0f / 120.0f;
    float play_speed = 1.0f;
    uint64_t seq = 0;
    std::array<uint32_t, 10> reserved{};
};
static_assert(sizeof(DummyBinaryFramePayload) == 64);

} // namespace

int main(int argc, char** argv) {
    size_t fast_iters = 100000;
    size_t lua_iters = 4000;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string_view(argv[i]) == "--fast-iters") {
            fast_iters = static_cast<size_t>(std::stoull(argv[i + 1]));
        } else if (std::string_view(argv[i]) == "--lua-iters") {
            lua_iters = static_cast<size_t>(std::stoull(argv[i + 1]));
        }
    }

    std::vector<BenchStats> results;

    // 1. TypedEventBus::FastChannel<FrameTickEvent> (0 / 4 / 16 raw subscribers)
    {
        using namespace ark::runtime;
        volatile uint64_t sink = 0;
        auto raw_cb = [](void* ctx, const FrameTickEvent& ev) {
            auto* acc = static_cast<volatile uint64_t*>(ctx);
            *acc = *acc + static_cast<uint64_t>(ev.dt > 0.0f ? 1u : 0u);
        };

        for (size_t sub_count : {size_t{0}, size_t{4}, size_t{16}}) {
            TypedEventBus bus;
            EventSubscriptionScope subs;
            for (size_t i = 0; i < sub_count; ++i) {
                subs.subscribe_raw<FrameTickEvent>(bus, raw_cb, const_cast<uint64_t*>(&sink),
                                                   static_cast<int32_t>(i));
            }
            auto ch = bus.bind_channel<FrameTickEvent>();
            const FrameTickEvent ev{1.0f / 120.0f};
            results.push_back(run_bench(
                "FastChannel<FrameTickEvent> (" + std::to_string(sub_count) + " subs)",
                2000, fast_iters, [&]() { ch.publish(ev); }));
        }
    }

    // 2. ModBus::publish_binary (64B payload, 0 / 4 C subscribers)
    {
        using namespace ark::core;
        volatile uint64_t sink = 0;
        auto bin_cb = [](const ArkModBinaryEvent* ev, void* ud) {
            auto* acc = static_cast<volatile uint64_t*>(ud);
            *acc = *acc + (ev ? ev->struct_size : 0u);
        };
        DummyBinaryFramePayload payload{};

        for (size_t sub_count : {size_t{0}, size_t{4}}) {
            ModBus bus;
            for (size_t i = 0; i < sub_count; ++i) {
                bus.subscribe_binary_c("bench.mod." + std::to_string(i), "ark.bench.frame",
                                       bin_cb, const_cast<uint64_t*>(&sink));
            }
            results.push_back(run_bench(
                "ModBus::publish_binary 64B (" + std::to_string(sub_count) + " subs)",
                2000, fast_iters, [&]() {
                    ++payload.seq;
                    (void)bus.publish_binary("bench.sender", "ark.bench.frame", 0x42544348u,
                                             &payload, sizeof(payload));
                }));
        }
    }

    // 3. ScopedTraceSection disabled fast path vs enabled sink
    {
        using namespace ark::core;
        TraceMarker::ScopedSinkGuard clear_guard(nullptr);
        results.push_back(run_bench(
            "ScopedTraceSection (disabled / null sink)",
            5000, fast_iters * 2, []() {
                ScopedTraceSection sec("lua.on_frame", "bench.mod.0");
            }));

        CountingTraceSink enabled_sink;
        TraceMarker::ScopedSinkGuard active_guard(&enabled_sink);
        results.push_back(run_bench(
            "ScopedTraceSection (enabled prefix:detail)",
            5000, fast_iters, []() {
                ScopedTraceSection sec("lua.on_frame", "bench.mod.0");
            }));
    }

    // 4. LuaScriptHost::dispatch_frame (0 / 1 / 5 / 10 Lua mods) + per-mod metrics snapshot
    std::vector<ark::runtime::ModResourceMetrics> multi_mod_snapshot;
    size_t multi_mod_vm_bytes = 0;
    {
        using namespace ark::runtime;
        for (size_t mod_count : {size_t{0}, size_t{1}, size_t{5}, size_t{10}}) {
            SilentLogger logger;
            ScriptHostConfig cfg;
            cfg.logger = &logger;
            LuaScriptHost host(std::move(cfg));
            lua_bind::register_root(host);
            lua_bind::register_events(host);

            for (size_t m = 0; m < mod_count; ++m) {
                const std::string mid = "bench.lua_mod_" + std::to_string(m);
                const std::string src =
                    "local acc = 0\n"
                    "ark.events.on_frame(function(dt, state)\n"
                    "  acc = acc + dt\n"
                    "  if state and state.paused then acc = acc + 0 end\n"
                    "end)\n";
                std::string err;
                if (!host.execute_script(mid, 0, src, &err)) {
                    std::cerr << "Lua bench setup failed for " << mid << ": " << err << "\n";
                    return 1;
                }
            }

            host.reset_mod_metrics();
            results.push_back(run_bench(
                "LuaScriptHost::dispatch_frame (" + std::to_string(mod_count) + " mods)",
                200, lua_iters, [&]() { host.dispatch_frame(1.0f / 120.0f); }));

            if (mod_count == 10) {
                multi_mod_snapshot = host.list_mod_metrics();
                multi_mod_vm_bytes = host.vm_memory_bytes();
            }
        }
    }

    // 5. Full RuntimeHost::handle_director_frame (2 Lua mods + 2 native C-ABI frame subscribers)
    {
        using namespace ark::runtime;
        using namespace ark::tests;
        const fs::path tmp = fs::temp_directory_path() /
                             ("ark_bench_frame_hot_" +
                              std::to_string(Clock::now().time_since_epoch().count()));
        std::error_code ec;
        fs::remove_all(tmp, ec);
        fs::create_directories(tmp, ec);

        RuntimeHostConfig cfg;
        configure_first_party_extensions(cfg);
        cfg.platform = "host-bench";
        cfg.base_files_dir = tmp.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::make_unique<DummyBinaryImage>();
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
        cfg.logger = std::make_unique<SilentLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(tmp);
        cfg.create_node_ops = [](const ark::core::IBinaryImage&, ark::core::ILogger*,
                                 const ark::core::RttiResolver*) {
            return std::make_unique<MockNodeOps>();
        };

        RuntimeHost host;
        const auto sum = host.start(std::move(cfg));
        if (!sum.error.empty() || !host.is_started()) {
            std::cerr << "RuntimeHost bench startup failed: " << sum.error << "\n";
            fs::remove_all(tmp, ec);
            return 1;
        }

        for (int m = 0; m < 2; ++m) {
            std::string err;
            host.lua_host()->execute_script(
                "bench.host_lua_" + std::to_string(m), 0,
                "local s = 0\nark.events.on_frame(function(dt) s = s + dt end)\n", &err);
        }

        volatile uint64_t native_ticks = 0;
        auto native_cb = [](float /*dt*/, void* ud) {
            auto* acc = static_cast<volatile uint64_t*>(ud);
            *acc = *acc + 1u;
        };
        const uint64_t h1 = host.c_abi_event_projection().subscribe_frame_tick(
            1, "bench.native_0", native_cb, const_cast<uint64_t*>(&native_ticks));
        const uint64_t h2 = host.c_abi_event_projection().subscribe_frame_tick(
            2, "bench.native_1", native_cb, const_cast<uint64_t*>(&native_ticks));

        results.push_back(run_bench(
            "RuntimeHost::handle_director_frame (2 Lua + 2 C-ABI)",
            200, lua_iters, [&]() { host.handle_director_frame(1.0f / 120.0f); }));

        host.c_abi_event_projection().unsubscribe_frame_tick(1, h1);
        host.c_abi_event_projection().unsubscribe_frame_tick(2, h2);
        host.shutdown();
        fs::remove_all(tmp, ec);
    }

    print_table(results);

    std::cout << "=== Lua memory and callback counts (per-mod VMs) ===\n";
    std::cout << "  Total live Lua memory (system + user VMs): " << multi_mod_vm_bytes << " bytes, "
              << multi_mod_snapshot.size() << " active frame mods\n";
    if (!multi_mod_snapshot.empty()) {
        uint64_t total_frame_us = 0;
        uint64_t worst_frame_us = 0;
        uint64_t total_alloc = 0;
        for (const auto& m : multi_mod_snapshot) {
            total_frame_us += m.total_frame_time_us;
            worst_frame_us = std::max(worst_frame_us, m.max_frame_time_us);
            total_alloc += m.total_alloc_bytes;
        }
        std::cout << "  Per-mod frame callbacks: " << multi_mod_snapshot.front().frame_callback_count
                  << " | Sum total_frame_time_us: " << total_frame_us
                  << " us | Worst max_frame_time_us: " << worst_frame_us
                  << " us | Total alloc across run: " << total_alloc << " bytes\n";
    }
    return 0;
}
