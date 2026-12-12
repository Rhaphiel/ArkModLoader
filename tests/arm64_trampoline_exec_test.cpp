/**
 * ArkModLoader Standalone AArch64 Trampoline Execution Harness (M8.12).
 *
 * Compiles for AArch64 Linux / Android and executes REAL relocated ARM64 prologues,
 * absolute detours, and lock-free indirect head-dispatch stubs under QEMU-user
 * (`qemu-aarch64-static`) or native ARM64 hardware using strict W^X page transitions
 * (`PROT_READ|PROT_WRITE` -> `PROT_READ|PROT_EXEC` + `__builtin___clear_cache`).
 *
 * Coverage:
 *   1. Standard stack-frame prologue + `encode_abs_jump` detour chaining to trampoline
 *   2. `ADRP + ADD` cross-page PC-relative global load relocated across separate mmap pages
 *   3. `ADR` PC-relative address load relocated across separate mmap pages
 *   4. `CBZ` (external) + `TBZ` (intra-prologue) conditional branches (all paths taken/not-taken)
 *   5. `B.EQ` (external) + `CBNZ` (external) conditional branches (all paths taken/not-taken)
 *   6. `LDR X0, #lit` (64-bit GPR) + `LDR W1, #lit` (32-bit GPR) + `LDR D0, #lit` (64-bit FP)
 *   7. `BL` function call inside the 16-byte prologue returning cleanly into the trampoline
 *   8. `encode_indirect_dispatch` lock-free atomic head-slot switching with zero code re-patching
 *   9. Virtual-call thunk SIMD arguments and stack unwinding
 *  10. Around-call scalar argument and return rewriting
 */

#include "ark/core/arm64_trampoline.hpp"
#include "ark_api.h"

#include <atomic>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(__aarch64__) && !defined(_WIN32)
#include <arm_neon.h>
#include <sys/mman.h>
#include <unwind.h>
#include <unistd.h>

extern "C" const unsigned char ark_vcall_thunks_begin[];
#endif

namespace {

int g_failures = 0;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] arm64_trampoline_exec_test.cpp:%d: %s\n", line, expr);
        ++g_failures;
    }
}

#define EXEC_CHECK(cond) check_impl((cond), #cond, __LINE__)

#if defined(__aarch64__) && !defined(_WIN32)

using ark::core::Arm64TrampolineBuilder;

struct CodeRegion {
    uint8_t* ptr = nullptr;
    size_t len = 0;

    explicit CodeRegion(size_t bytes) {
        const long ps = sysconf(_SC_PAGESIZE);
        const size_t page = ps > 0 ? static_cast<size_t>(ps) : 4096u;
        len = ((bytes + page - 1u) / page) * page;
        void* p = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) {
            ptr = static_cast<uint8_t*>(p);
        }
    }

    ~CodeRegion() {
        if (ptr) {
            munmap(ptr, len);
        }
    }

    CodeRegion(const CodeRegion&) = delete;
    CodeRegion& operator=(const CodeRegion&) = delete;

    bool make_rw() noexcept {
        return ptr && mprotect(ptr, len, PROT_READ | PROT_WRITE) == 0;
    }

    bool make_rx() noexcept {
        if (!ptr) return false;
        __builtin___clear_cache(reinterpret_cast<char*>(ptr), reinterpret_cast<char*>(ptr + len));
        return mprotect(ptr, len, PROT_READ | PROT_EXEC) == 0;
    }
};

void write_u32(uint8_t* base, size_t offset, uint32_t insn) {
    std::memcpy(base + offset, &insn, sizeof(insn));
}

void write_u64(uint8_t* base, size_t offset, uint64_t val) {
    std::memcpy(base + offset, &val, sizeof(val));
}

uint32_t encode_adrp(uint32_t rd, int64_t page_delta_4k) {
    const uint32_t imm21 = static_cast<uint32_t>(page_delta_4k) & 0x1FFFFFu;
    const uint32_t immlo = imm21 & 0x3u;
    const uint32_t immhi = (imm21 >> 2) & 0x7FFFFu;
    return 0x90000000u | (immlo << 29) | (immhi << 5) | (rd & 0x1Fu);
}

uint32_t encode_adr(uint32_t rd, int64_t byte_delta) {
    const uint32_t imm21 = static_cast<uint32_t>(byte_delta) & 0x1FFFFFu;
    const uint32_t immlo = imm21 & 0x3u;
    const uint32_t immhi = (imm21 >> 2) & 0x7FFFFu;
    return 0x10000000u | (immlo << 29) | (immhi << 5) | (rd & 0x1Fu);
}

using Add2Fn = int64_t (*)(int64_t, int64_t);
std::atomic<void*> g_tramp_add2{nullptr};

int64_t detour_add_1000(int64_t a, int64_t b) {
    auto orig = reinterpret_cast<Add2Fn>(g_tramp_add2.load(std::memory_order_acquire));
    return orig ? (orig(a, b) + 1000) : -1;
}

int64_t detour_add_100(int64_t a, int64_t b) {
    auto orig = reinterpret_cast<Add2Fn>(g_tramp_add2.load(std::memory_order_acquire));
    return orig ? (orig(a, b) + 100) : -1;
}

int64_t detour_add_500(int64_t a, int64_t b) {
    auto orig = reinterpret_cast<Add2Fn>(g_tramp_add2.load(std::memory_order_acquire));
    return orig ? (orig(a, b) + 500) : -1;
}

void test_1_standard_prologue_and_abs_detour() {
    CodeRegion target(4096);
    CodeRegion tramp(4096);
    EXEC_CHECK(target.ptr && tramp.ptr);

    // int64_t fn(int64_t a, int64_t b) { return a + b + 10 + 7; }
    write_u32(target.ptr, 0x00, 0xA9BF7BFDu); // STP X29, X30, [SP, #-16]!
    write_u32(target.ptr, 0x04, 0x910003FDu); // MOV X29, SP
    write_u32(target.ptr, 0x08, 0x8B010000u); // ADD X0, X0, X1
    write_u32(target.ptr, 0x0C, 0x91002800u); // ADD X0, X0, #10
    write_u32(target.ptr, 0x10, 0x91001C00u); // ADD X0, X0, #7
    write_u32(target.ptr, 0x14, 0xA8C17BFDu); // LDP X29, X30, [SP], #16
    write_u32(target.ptr, 0x18, 0xD65F03C0u); // RET

    EXEC_CHECK(target.make_rx());
    auto fn = reinterpret_cast<Add2Fn>(target.ptr);
    EXEC_CHECK(fn(10, 25) == 52);

    const auto built = Arm64TrampolineBuilder::build(
        reinterpret_cast<uint64_t>(target.ptr), target.ptr, reinterpret_cast<uint64_t>(tramp.ptr));
    EXEC_CHECK(built.ok && built.relocated_count == 0);
    std::memcpy(tramp.ptr, built.trampoline_code.data(), built.trampoline_code.size());
    EXEC_CHECK(tramp.make_rx());
    g_tramp_add2.store(tramp.ptr, std::memory_order_release);

    EXEC_CHECK(target.make_rw());
    Arm64TrampolineBuilder::encode_abs_jump(reinterpret_cast<uint64_t>(&detour_add_1000), target.ptr);
    EXEC_CHECK(target.make_rx());

    EXEC_CHECK(fn(10, 25) == 1052);
    std::printf("  [PASS] 1. Standard prologue + abs detour + trampoline\n");
}

void test_2_adrp_cross_page_relocation() {
    CodeRegion target(16384); // Guarantees at least 2 distinct 4KB ARM64 pages
    CodeRegion tramp(4096);
    EXEC_CHECK(target.ptr && tramp.ptr);

    const uint64_t fn_pc = reinterpret_cast<uint64_t>(target.ptr);
    const uint64_t data_addr = fn_pc + 0x1120u;
    constexpr uint64_t kMagic = 0xDEADBEEFCAFE1234ull;
    write_u64(target.ptr, 0x1120u, kMagic);

    const int64_t page_delta =
        (static_cast<int64_t>(data_addr & ~0xFFFull) - static_cast<int64_t>(fn_pc & ~0xFFFull)) >> 12;
    const uint32_t page_off = static_cast<uint32_t>(data_addr & 0xFFFu);

    write_u32(target.ptr, 0x00, encode_adrp(0u, page_delta));                // ADRP X0, data_page
    write_u32(target.ptr, 0x04, 0x91000000u | (page_off << 10));             // ADD  X0, X0, #page_off
    write_u32(target.ptr, 0x08, 0xF9400000u);                                // LDR  X0, [X0]
    write_u32(target.ptr, 0x0C, 0xD503201Fu);                                // NOP
    write_u32(target.ptr, 0x10, 0x91000400u);                                // ADD  X0, X0, #1
    write_u32(target.ptr, 0x14, 0xD65F03C0u);                                // RET

    const auto built = Arm64TrampolineBuilder::build(fn_pc, target.ptr, reinterpret_cast<uint64_t>(tramp.ptr));
    EXEC_CHECK(built.ok && built.relocated_count == 1);
    std::memcpy(tramp.ptr, built.trampoline_code.data(), built.trampoline_code.size());
    EXEC_CHECK(target.make_rx() && tramp.make_rx());

    using Fn0 = uint64_t (*)();
    auto orig_fn = reinterpret_cast<Fn0>(target.ptr);
    auto tramp_fn = reinterpret_cast<Fn0>(tramp.ptr);
    EXEC_CHECK(orig_fn() == kMagic + 1u);
    EXEC_CHECK(tramp_fn() == kMagic + 1u);
    std::printf("  [PASS] 2. ADRP + ADD cross-page relocation\n");
}

void test_3_adr_pc_relative_relocation() {
    CodeRegion target(4096);
    CodeRegion tramp(4096);
    EXEC_CHECK(target.ptr && tramp.ptr);

    constexpr uint64_t kMagic = 0x1122334455667788ull;
    write_u64(target.ptr, 0x40u, kMagic);

    write_u32(target.ptr, 0x00, encode_adr(0u, 0x40)); // ADR X0, +0x40
    write_u32(target.ptr, 0x04, 0xF9400000u);          // LDR X0, [X0]
    write_u32(target.ptr, 0x08, 0xD503201Fu);          // NOP
    write_u32(target.ptr, 0x0C, 0xD503201Fu);          // NOP
    write_u32(target.ptr, 0x10, 0xD65F03C0u);          // RET

    const auto built = Arm64TrampolineBuilder::build(
        reinterpret_cast<uint64_t>(target.ptr), target.ptr, reinterpret_cast<uint64_t>(tramp.ptr));
    EXEC_CHECK(built.ok && built.relocated_count == 1);
    std::memcpy(tramp.ptr, built.trampoline_code.data(), built.trampoline_code.size());
    EXEC_CHECK(target.make_rx() && tramp.make_rx());

    using Fn0 = uint64_t (*)();
    EXEC_CHECK(reinterpret_cast<Fn0>(tramp.ptr)() == kMagic);
    std::printf("  [PASS] 3. ADR PC-relative relocation\n");
}

void test_4_cbz_external_and_tbz_intra_prologue() {
    CodeRegion target(4096);
    CodeRegion tramp(4096);
    EXEC_CHECK(target.ptr && tramp.ptr);

    // int64_t fn(int64_t x0):
    //   if (x0 == 0) return 100;
    //   if ((x0 & 1) == 0) return x0 + 1;   (intra-prologue TBZ skips ADD #10)
    //   return x0 + 10 + 1;
    write_u32(target.ptr, 0x00, 0xB4000100u); // CBZ  X0, +0x20
    write_u32(target.ptr, 0x04, 0x36000040u); // TBZ  W0, #0, +8 (-> insn[3] @ +0x0C)
    write_u32(target.ptr, 0x08, 0x91002800u); // ADD  X0, X0, #10
    write_u32(target.ptr, 0x0C, 0x91000400u); // ADD  X0, X0, #1
    write_u32(target.ptr, 0x10, 0xD65F03C0u); // RET
    write_u32(target.ptr, 0x20, 0xD2800C80u); // MOVZ X0, #100
    write_u32(target.ptr, 0x24, 0xD65F03C0u); // RET

    const auto built = Arm64TrampolineBuilder::build(
        reinterpret_cast<uint64_t>(target.ptr), target.ptr, reinterpret_cast<uint64_t>(tramp.ptr));
    EXEC_CHECK(built.ok && built.relocated_count == 2);
    std::memcpy(tramp.ptr, built.trampoline_code.data(), built.trampoline_code.size());
    EXEC_CHECK(target.make_rx() && tramp.make_rx());

    using Fn1 = int64_t (*)(int64_t);
    auto tramp_fn = reinterpret_cast<Fn1>(tramp.ptr);
    EXEC_CHECK(tramp_fn(0) == 100);
    EXEC_CHECK(tramp_fn(2) == 3);
    EXEC_CHECK(tramp_fn(3) == 14);
    std::printf("  [PASS] 4. CBZ (external) + TBZ (intra-prologue) branch execution\n");
}

void test_5_bcond_and_cbnz_external() {
    CodeRegion target(4096);
    CodeRegion tramp(4096);
    EXEC_CHECK(target.ptr && tramp.ptr);

    // int64_t fn(int64_t x0):
    //   if (x0 == 5) return 555;
    //   if (x0 != 0) return 999;
    //   return 7;
    write_u32(target.ptr, 0x00, 0xF100141Fu); // CMP  X0, #5 (SUBS XZR, X0, #5)
    write_u32(target.ptr, 0x04, 0x540000E0u); // B.EQ +0x1C (-> +0x20)
    write_u32(target.ptr, 0x08, 0xB5000100u); // CBNZ X0, +0x20 (-> +0x28)
    write_u32(target.ptr, 0x0C, 0xD28000E0u); // MOVZ X0, #7
    write_u32(target.ptr, 0x10, 0xD65F03C0u); // RET
    write_u32(target.ptr, 0x20, 0xD2804560u); // MOVZ X0, #555 (555 << 5 = 0x4560)
    write_u32(target.ptr, 0x24, 0xD65F03C0u); // RET
    write_u32(target.ptr, 0x28, 0xD2807CE0u); // MOVZ X0, #999 (999 << 5 = 0x7CE0)
    write_u32(target.ptr, 0x2C, 0xD65F03C0u); // RET

    const auto built = Arm64TrampolineBuilder::build(
        reinterpret_cast<uint64_t>(target.ptr), target.ptr, reinterpret_cast<uint64_t>(tramp.ptr));
    EXEC_CHECK(built.ok && built.relocated_count == 2);
    std::memcpy(tramp.ptr, built.trampoline_code.data(), built.trampoline_code.size());
    EXEC_CHECK(target.make_rx() && tramp.make_rx());

    using Fn1 = int64_t (*)(int64_t);
    auto tramp_fn = reinterpret_cast<Fn1>(tramp.ptr);
    EXEC_CHECK(tramp_fn(5) == 555);
    EXEC_CHECK(tramp_fn(42) == 999);
    EXEC_CHECK(tramp_fn(0) == 7);
    std::printf("  [PASS] 5. B.EQ + CBNZ external branch execution\n");
}

void test_6_ldr_gpr_and_fp_literals() {
    // 6a. GPR 64-bit & 32-bit literal loads
    {
        CodeRegion target(4096);
        CodeRegion tramp(4096);
        EXEC_CHECK(target.ptr && tramp.ptr);

        constexpr uint64_t kLit64 = 0x0102030405060708ull;
        constexpr uint32_t kLit32 = 0x00000042u;
        write_u64(target.ptr, 0x20u, kLit64);
        write_u32(target.ptr, 0x28u, kLit32);

        write_u32(target.ptr, 0x00, 0x58000100u); // LDR X0, +0x20
        write_u32(target.ptr, 0x04, 0x18000121u); // LDR W1, +0x24 (-> +0x28)
        write_u32(target.ptr, 0x08, 0x8B010000u); // ADD X0, X0, X1
        write_u32(target.ptr, 0x0C, 0xD503201Fu); // NOP
        write_u32(target.ptr, 0x10, 0xD65F03C0u); // RET

        const auto built = Arm64TrampolineBuilder::build(
            reinterpret_cast<uint64_t>(target.ptr), target.ptr, reinterpret_cast<uint64_t>(tramp.ptr));
        EXEC_CHECK(built.ok && built.relocated_count == 2);
        std::memcpy(tramp.ptr, built.trampoline_code.data(), built.trampoline_code.size());
        EXEC_CHECK(target.make_rx() && tramp.make_rx());

        using Fn0 = uint64_t (*)();
        EXEC_CHECK(reinterpret_cast<Fn0>(tramp.ptr)() == kLit64 + kLit32);
    }

    // 6b. FP 64-bit double literal load (`LDR D0, +0x20`)
    {
        CodeRegion target(4096);
        CodeRegion tramp(4096);
        EXEC_CHECK(target.ptr && tramp.ptr);

        constexpr double kPi = 3.141592653589793;
        uint64_t pi_bits = 0;
        std::memcpy(&pi_bits, &kPi, sizeof(pi_bits));
        write_u64(target.ptr, 0x20u, pi_bits);

        write_u32(target.ptr, 0x00, 0x5C000100u); // LDR D0, +0x20
        write_u32(target.ptr, 0x04, 0xD503201Fu); // NOP
        write_u32(target.ptr, 0x08, 0xD503201Fu); // NOP
        write_u32(target.ptr, 0x0C, 0xD503201Fu); // NOP
        write_u32(target.ptr, 0x10, 0xD65F03C0u); // RET

        const auto built = Arm64TrampolineBuilder::build(
            reinterpret_cast<uint64_t>(target.ptr), target.ptr, reinterpret_cast<uint64_t>(tramp.ptr));
        EXEC_CHECK(built.ok && built.relocated_count == 1);
        std::memcpy(tramp.ptr, built.trampoline_code.data(), built.trampoline_code.size());
        EXEC_CHECK(target.make_rx() && tramp.make_rx());

        using FnD = double (*)();
        EXEC_CHECK(reinterpret_cast<FnD>(tramp.ptr)() == kPi);
    }
    std::printf("  [PASS] 6. LDR literal (GPR 64-bit, GPR 32-bit, FP 64-bit) execution\n");
}

void test_7_bl_inside_prologue() {
    CodeRegion target(4096);
    CodeRegion tramp(4096);
    EXEC_CHECK(target.ptr && tramp.ptr);

    // Caller @ +0x00: STP X29, X30; BL +0x1C (-> helper @ +0x20); ADD X0, X0, #3; LDP; RET
    write_u32(target.ptr, 0x00, 0xA9BF7BFDu); // STP X29, X30, [SP, #-16]!
    write_u32(target.ptr, 0x04, 0x94000007u); // BL  +0x1C (-> +0x20)
    write_u32(target.ptr, 0x08, 0x91000C00u); // ADD X0, X0, #3
    write_u32(target.ptr, 0x0C, 0xA8C17BFDu); // LDP X29, X30, [SP], #16
    write_u32(target.ptr, 0x10, 0xD65F03C0u); // RET
    // Helper @ +0x20: return x0 + 77
    write_u32(target.ptr, 0x20, 0x91013400u); // ADD X0, X0, #77 (77 << 10 = 0x13400)
    write_u32(target.ptr, 0x24, 0xD65F03C0u); // RET

    const auto built = Arm64TrampolineBuilder::build(
        reinterpret_cast<uint64_t>(target.ptr), target.ptr, reinterpret_cast<uint64_t>(tramp.ptr));
    EXEC_CHECK(built.ok && built.relocated_count == 1);
    std::memcpy(tramp.ptr, built.trampoline_code.data(), built.trampoline_code.size());
    EXEC_CHECK(target.make_rx() && tramp.make_rx());

    using Fn1 = int64_t (*)(int64_t);
    EXEC_CHECK(reinterpret_cast<Fn1>(tramp.ptr)(20) == 100);
    std::printf("  [PASS] 7. BL call inside prologue (BLR X16 return to trampoline)\n");
}

void test_8_indirect_dispatch_lock_free_rewire() {
    CodeRegion target(4096);
    CodeRegion tramp(4096);
    CodeRegion stub(4096);
    EXEC_CHECK(target.ptr && tramp.ptr && stub.ptr);

    // Target: return a + b + 10 + 7
    write_u32(target.ptr, 0x00, 0xA9BF7BFDu);
    write_u32(target.ptr, 0x04, 0x910003FDu);
    write_u32(target.ptr, 0x08, 0x8B010000u);
    write_u32(target.ptr, 0x0C, 0x91002800u);
    write_u32(target.ptr, 0x10, 0x91001C00u);
    write_u32(target.ptr, 0x14, 0xA8C17BFDu);
    write_u32(target.ptr, 0x18, 0xD65F03C0u);

    const auto built = Arm64TrampolineBuilder::build(
        reinterpret_cast<uint64_t>(target.ptr), target.ptr, reinterpret_cast<uint64_t>(tramp.ptr));
    EXEC_CHECK(built.ok);
    std::memcpy(tramp.ptr, built.trampoline_code.data(), built.trampoline_code.size());
    EXEC_CHECK(tramp.make_rx());
    g_tramp_add2.store(tramp.ptr, std::memory_order_release);

    std::atomic<void*> head_slot{tramp.ptr};
    Arm64TrampolineBuilder::encode_indirect_dispatch(reinterpret_cast<uint64_t>(&head_slot), stub.ptr);
    EXEC_CHECK(stub.make_rx());

    Arm64TrampolineBuilder::encode_abs_jump(reinterpret_cast<uint64_t>(stub.ptr), target.ptr);
    EXEC_CHECK(target.make_rx());

    auto fn = reinterpret_cast<Add2Fn>(target.ptr);
    EXEC_CHECK(fn(5, 7) == 29);

    head_slot.store(reinterpret_cast<void*>(&detour_add_100), std::memory_order_release);
    EXEC_CHECK(fn(5, 7) == 129);

    head_slot.store(reinterpret_cast<void*>(&detour_add_500), std::memory_order_release);
    EXEC_CHECK(fn(5, 7) == 529);

    head_slot.store(tramp.ptr, std::memory_order_release);
    EXEC_CHECK(fn(5, 7) == 29);
    std::printf("  [PASS] 8. Lock-free indirect dispatch head-slot rewiring\n");
}

struct VCallProbe {
    unsigned unwind_frames = 0;
    bool edit_low_lane = false;
};

float vcall_scalar_original(VCallProbe* probe, float value) {
    _Unwind_Backtrace([](_Unwind_Context*, void* data) {
        ++*static_cast<unsigned*>(data);
        return _URC_NO_REASON;
    }, &probe->unwind_frames);
    return value + 1.0f;
}

using Vector = uint64x2_t;
using VCall = Vector (*)(VCallProbe*, Vector, Vector, Vector, Vector, Vector, Vector, Vector, Vector);

Vector vcall_original(VCallProbe*, Vector a, Vector b, Vector c, Vector d,
                      Vector e, Vector f, Vector g, Vector h) {
    return a + b + c + d + e + f + g + h;
}

[[gnu::noinline]] Vector call_vcall_thunk(VCallProbe& probe) {
    constexpr size_t kSlot = 17;
    const auto thunk = reinterpret_cast<VCall>(reinterpret_cast<uintptr_t>(ark_vcall_thunks_begin + kSlot * 12));
    Vector value = thunk(&probe, Vector{1, 10}, Vector{2, 20}, Vector{3, 30}, Vector{4, 40},
                         Vector{5, 50}, Vector{6, 60}, Vector{7, 70}, Vector{8, 80});
    return value + Vector{0, 1};
}

void test_9_vcall_thunk_simd_and_unwind() {
    VCallProbe probe;
    auto result = call_vcall_thunk(probe);
    EXEC_CHECK(vgetq_lane_u64(result, 0) == 36);
    EXEC_CHECK(vgetq_lane_u64(result, 1) == 361);
    EXEC_CHECK(probe.unwind_frames >= 4);

    probe.edit_low_lane = true;
    probe.unwind_frames = 0;
    result = call_vcall_thunk(probe);
    EXEC_CHECK(vgetq_lane_u64(result, 0) == 136);
    EXEC_CHECK(vgetq_lane_u64(result, 1) == 361);
    EXEC_CHECK(probe.unwind_frames >= 4);
}

void test_10_vcall_around_returns() {
    VCallProbe probe;
    const auto thunk = reinterpret_cast<float (*)(VCallProbe*, float)>(
        reinterpret_cast<uintptr_t>(ark_vcall_thunks_begin + 18 * 12));
    EXEC_CHECK(thunk(&probe, 10.0f) == 14.0f);
    EXEC_CHECK(probe.unwind_frames >= 5);
}

#endif // defined(__aarch64__) && !defined(_WIN32)

} // namespace

#if defined(__aarch64__) && !defined(_WIN32)
extern "C" void ark_vcall_invoke_original(void*, ArkVCallFrame&);
extern "C" void* ark_vcall_route(VCallProbe* probe, size_t slot, ArkVCallFrame* frame) noexcept {
    if (slot == 18) {
        frame->fpr[0] = std::bit_cast<uint32_t>(12.0f);
        ark_vcall_invoke_original(reinterpret_cast<void*>(&vcall_scalar_original), *frame);
        EXEC_CHECK(std::bit_cast<float>(static_cast<uint32_t>(frame->return_fpr[0])) == 13.0f);
        frame->return_fpr[0] = std::bit_cast<uint32_t>(14.0f);
        return nullptr;
    }
    EXEC_CHECK(slot == 17);
    for (size_t lane = 0; lane < 8; ++lane) EXEC_CHECK(frame->fpr[lane] == lane + 1);
    _Unwind_Backtrace([](_Unwind_Context*, void* data) {
        ++*static_cast<unsigned*>(data);
        return _URC_NO_REASON;
    }, &probe->unwind_frames);
    if (probe->edit_low_lane) frame->fpr[7] += 100;
    return reinterpret_cast<void*>(&vcall_original);
}
#endif

int main() {
#if defined(__aarch64__) && !defined(_WIN32)
    std::printf("=== ArkModLoader AArch64 Trampoline Execution Harness (M8.12) ===\n");
    test_1_standard_prologue_and_abs_detour();
    test_2_adrp_cross_page_relocation();
    test_3_adr_pc_relative_relocation();
    test_4_cbz_external_and_tbz_intra_prologue();
    test_5_bcond_and_cbnz_external();
    test_6_ldr_gpr_and_fp_literals();
    test_7_bl_inside_prologue();
    test_8_indirect_dispatch_lock_free_rewire();
    test_9_vcall_thunk_simd_and_unwind();
    test_10_vcall_around_returns();
    if (g_failures == 0) {
        std::printf("=== AArch64 Trampoline Execution Complete: 10 cases passed ===\n");
        return 0;
    }
    std::fprintf(stderr, "=== AArch64 Trampoline Execution FAILED: %d failure(s) ===\n", g_failures);
    return 1;
#else
    std::printf("[SKIP] arm64_trampoline_exec_test requires an AArch64 POSIX target (or qemu-aarch64-static)\n");
    return 77;
#endif
}
