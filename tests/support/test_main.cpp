#include "support/test_assert.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <string_view>

#include "ark/core/binding_profile.hpp"
#include "game/embedded_profile_source.hpp"

namespace ark::tests {
int g_tests_failed = 0;
int g_tests_skipped = 0;
int g_tests_partial_skips = 0;
bool g_current_test_skipped = false;

namespace {

std::string read_env_var(const char* name) {
#if defined(_WIN32)
    char* raw = nullptr;
    size_t len = 0;
    if (_dupenv_s(&raw, &len, name) != 0 || !raw) {
        return {};
    }
    std::string out(raw);
    std::free(raw);
    return out;
#else
    const char* raw = std::getenv(name);
    return raw ? std::string(raw) : std::string{};
#endif
}

} // namespace

bool baseline_so_required_by_env() noexcept {
    try {
        const std::string v = read_env_var("ARK_TESTS_REQUIRE_BASELINE_SO");
        return v == "1" || v == "true" || v == "TRUE" || v == "yes";
    } catch (...) {
        return false;
    }
}

std::string find_baseline_so_path() {
    namespace fs = std::filesystem;
    const std::string override_path = read_env_var("ARK_BASELINE_SO_PATH");
    if (!override_path.empty()) {
        if (override_path == "NONE" || override_path == "none" || override_path == "0") {
            return {};
        }
        std::error_code ec;
        return fs::is_regular_file(override_path, ec) ? override_path : std::string{};
    }

    static constexpr const char* kCandidates[] = {
        "libcocos2dcpp.so",
        "../libcocos2dcpp.so",
        "../../libcocos2dcpp.so",
        "Others/game_binaries/baseline/libcocos2dcpp.so",
        "../Others/game_binaries/baseline/libcocos2dcpp.so",
        "../../Others/game_binaries/baseline/libcocos2dcpp.so",
    };
    for (const char* candidate : kCandidates) {
        std::error_code ec;
        if (fs::is_regular_file(candidate, ec)) {
            return candidate;
        }
    }
    return {};
}

} // namespace ark::tests

int main(int argc, char** argv) {
    using namespace ark::tests;
    const ark::core::BindingProfileLoader::ScopedSourceGuard default_arcaea_profiles(
        &ark::bindings::arcaea_embedded_profile_source());

    bool list_only = false;
    std::optional<uint32_t> stress_seed;
    std::string exact_case;
    std::string filter_substr;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--list-tests" || arg == "-ltc") {
            list_only = true;
        } else if (arg == "--stress") {
            stress_seed = std::random_device{}();
        } else if (arg.starts_with("--stress=")) {
            const auto value = arg.substr(9);
            uint32_t seed = 0;
            const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), seed);
            if (ec != std::errc{} || end != value.data() + value.size()) {
                std::cerr << "Invalid stress seed\n";
                return 2;
            }
            stress_seed = seed;
        } else if (arg.starts_with("--test-case=")) {
            exact_case = std::string(arg.substr(12));
        } else if (arg.starts_with("-tc=")) {
            exact_case = std::string(arg.substr(4));
        } else if ((arg == "--test-case" || arg == "-tc") && i + 1 < argc) {
            exact_case = argv[++i];
        } else if (arg.starts_with("--filter=")) {
            filter_substr = std::string(arg.substr(9));
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: <test_binary> [--list-tests] [--test-case=<name>] [--filter=<substr>] [--stress[=<seed>]]\n";
            return 0;
        } else {
            std::cerr << "Unknown test runner argument: " << arg << "\n";
            return 2;
        }
    }

    const auto& tests = test_registry();
    if (list_only) {
        for (const auto& tc : tests) {
            std::cout << tc.suite << "." << tc.name << "\n";
        }
        return 0;
    }

    int cases_run = 0;
    int cases_failed = 0;
    int cases_skipped = 0;

    auto ordered = tests;
    if (stress_seed) std::cout << "Stress seed " << *stress_seed << std::endl;
    std::mt19937 random(stress_seed.value_or(0));
    for (int round = 0; round < (stress_seed ? 3 : 1); ++round) {
        if (stress_seed) std::shuffle(ordered.begin(), ordered.end(), random);
        for (const auto& tc : ordered) {
            const std::string full_name = std::string(tc.suite) + "." + std::string(tc.name);
            if (!exact_case.empty() && exact_case != tc.name && exact_case != full_name) {
                continue;
            }
            if (!filter_substr.empty() && full_name.find(filter_substr) == std::string::npos) {
                continue;
            }

            ++cases_run;
            g_current_test_skipped = false;
            const int fail_before = g_tests_failed;
            const auto t0 = std::chrono::steady_clock::now();
            try {
                tc.fn();
            } catch (const std::exception& ex) {
                ++g_tests_failed;
                std::cerr << "[FAIL] " << full_name << " threw std::exception: " << ex.what() << "\n";
            } catch (...) {
                ++g_tests_failed;
                std::cerr << "[FAIL] " << full_name << " threw unknown exception\n";
            }
            const auto t1 = std::chrono::steady_clock::now();
            const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

            if (g_tests_failed != fail_before) {
                ++cases_failed;
                std::cerr << "[FAIL] " << full_name << " (" << std::fixed << std::setprecision(2) << ms << " ms)\n";
            } else if (g_current_test_skipped) {
                ++cases_skipped;
                ++g_tests_skipped;
                std::cout << "[SKIP] " << full_name << " (" << std::fixed << std::setprecision(2) << ms << " ms)\n";
            } else {
                std::cout << "[PASS] " << full_name << " (" << std::fixed << std::setprecision(2) << ms << " ms)\n";
            }
        }
    }

    if (cases_run == 0) {
        std::cerr << "[FAIL] No test cases matched";
        if (!exact_case.empty()) std::cerr << " --test-case=" << exact_case;
        if (!filter_substr.empty()) std::cerr << " --filter=" << filter_substr;
        std::cerr << "\n";
        return 1;
    }

    const int cases_passed = cases_run - cases_failed - cases_skipped;
    std::cout << "Summary: " << cases_passed << "/" << cases_run << " passed";
    if (cases_skipped > 0) std::cout << ", " << cases_skipped << " skipped";
    if (g_tests_partial_skips > 0) std::cout << ", " << g_tests_partial_skips << " partial-so-skips";
    std::cout << ".\n";

    if (cases_failed > 0 || g_tests_failed > 0) {
        return 1;
    }
    if (cases_skipped > 0 && cases_skipped == cases_run) {
        return kTestSkipReturnCode;
    }
    return 0;
}
