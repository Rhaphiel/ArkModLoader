#include "wasm_host/wasm_module.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <utility>

#include "ark_api.h"

namespace ark::runtime {
namespace {

constexpr uint32_t kStackBytes = 96u * 1024u;
constexpr std::array<uint8_t, 8> kWasmHeader{0, 'a', 's', 'm', 1, 0, 0, 0};
constexpr uint32_t kMaxSectionEntries = 65536u;
constexpr uint32_t kMaxModuleLocals = 131072u;
constexpr size_t kMaxSingleWamrAlloc = 68u * 1024u * 1024u;
constexpr size_t kMaxTotalWamrAlloc = 96u * 1024u * 1024u;

struct alignas(16) BoundedAllocHeader {
    size_t size;
};

std::atomic<size_t>& wamr_live_bytes() noexcept {
    static std::atomic<size_t> bytes{0};
    return bytes;
}

bool reserve_wamr_bytes(size_t delta) {
    auto& live = wamr_live_bytes();
    size_t used = live.load(std::memory_order_relaxed);
    while (delta <= kMaxTotalWamrAlloc - used) {
        if (live.compare_exchange_weak(used, used + delta,
                                       std::memory_order_acq_rel,
                                       std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

void* wamr_bounded_malloc(unsigned int size) {
    const size_t req = size == 0 ? 1u : static_cast<size_t>(size);
    if (req > kMaxSingleWamrAlloc) return nullptr;
    const size_t total = sizeof(BoundedAllocHeader) + req;
    if (!reserve_wamr_bytes(req)) return nullptr;
    auto* hdr = static_cast<BoundedAllocHeader*>(std::malloc(total));
    if (!hdr) {
        wamr_live_bytes().fetch_sub(req, std::memory_order_relaxed);
        return nullptr;
    }
    hdr->size = req;
    return hdr + 1;
}

void wamr_bounded_free(void* ptr) {
    if (!ptr) return;
    auto* hdr = static_cast<BoundedAllocHeader*>(ptr) - 1;
    const size_t old_size = hdr->size;
    std::free(hdr);
    wamr_live_bytes().fetch_sub(old_size, std::memory_order_relaxed);
}

void* wamr_bounded_realloc(void* ptr, unsigned int size) {
    if (!ptr) return wamr_bounded_malloc(size);
    if (size == 0) {
        wamr_bounded_free(ptr);
        return nullptr;
    }
    const size_t req = static_cast<size_t>(size);
    if (req > kMaxSingleWamrAlloc) return nullptr;
    auto* old_hdr = static_cast<BoundedAllocHeader*>(ptr) - 1;
    const size_t old_size = old_hdr->size;
    if (req > old_size && !reserve_wamr_bytes(req - old_size)) return nullptr;
    auto* new_hdr = static_cast<BoundedAllocHeader*>(
        std::realloc(old_hdr, sizeof(BoundedAllocHeader) + req));
    if (!new_hdr) {
        if (req > old_size) wamr_live_bytes().fetch_sub(req - old_size, std::memory_order_relaxed);
        return nullptr;
    }
    if (req < old_size) wamr_live_bytes().fetch_sub(old_size - req, std::memory_order_relaxed);
    new_hdr->size = req;
    return new_hdr + 1;
}

bool read_uleb32(std::span<const uint8_t> data, size_t& pos, uint32_t& out) {
    uint32_t value = 0;
    uint32_t shift = 0;
    for (int i = 0; i < 5; ++i) {
        if (pos >= data.size()) return false;
        const uint8_t byte = data[pos++];
        if (i == 4 && (byte & 0xf0u) != 0) return false;
        value |= static_cast<uint32_t>(byte & 0x7fu) << shift;
        if ((byte & 0x80u) == 0) {
            out = value;
            return true;
        }
        shift += 7;
    }
    return false;
}

// Pre-validate Wasm v1 section headers & vector counts before WAMR allocates section tables,
// preventing small crafted binaries from triggering huge loader allocations (OOM bombs).
bool validate_wasm_sections(std::span<const uint8_t> bytes, std::string& error) {
    size_t pos = kWasmHeader.size();
    uint64_t module_locals = 0;
    while (pos < bytes.size()) {
        const uint8_t section_id = bytes[pos++];
        if (section_id > 12u) {
            error = "Invalid WebAssembly section id";
            return false;
        }
        uint32_t section_size = 0;
        if (!read_uleb32(bytes, pos, section_size) || section_size > bytes.size() - pos) {
            error = "Truncated WebAssembly section";
            return false;
        }
        const std::span<const uint8_t> body = bytes.subspan(pos, section_size);
        pos += section_size;

        // Sections 1..7, 9..11 begin with a vector count; every element occupies >= 1 byte.
        const bool is_vector_section =
            (section_id >= 1u && section_id <= 7u) ||
            (section_id >= 9u && section_id <= 11u);
        if (is_vector_section) {
            size_t spos = 0;
            uint32_t count = 0;
            if (!read_uleb32(body, spos, count) || count > body.size() - spos ||
                count > kMaxSectionEntries) {
                error = "WebAssembly section entry count exceeds section bounds";
                return false;
            }
            if (section_id == 10u) {
                for (uint32_t i = 0; i < count; ++i) {
                    uint32_t fn_size = 0;
                    if (!read_uleb32(body, spos, fn_size) || fn_size > body.size() - spos) {
                        error = "Truncated WebAssembly code entry";
                        return false;
                    }
                    const std::span<const uint8_t> fn_body = body.subspan(spos, fn_size);
                    spos += fn_size;
                    size_t fpos = 0;
                    uint32_t local_decls = 0;
                    if (!read_uleb32(fn_body, fpos, local_decls) ||
                        local_decls > fn_body.size() - fpos ||
                        local_decls > kMaxSectionEntries) {
                        error = "WebAssembly function local count exceeds bounds";
                        return false;
                    }
                    uint64_t total_locals = 0;
                    for (uint32_t j = 0; j < local_decls; ++j) {
                        uint32_t n = 0;
                        if (!read_uleb32(fn_body, fpos, n) || fpos >= fn_body.size()) {
                            error = "Truncated WebAssembly local declaration";
                            return false;
                        }
                        ++fpos; // valtype byte
                        total_locals += n;
                        if (total_locals > kMaxSectionEntries) {
                            error = "WebAssembly function local count exceeds limit";
                            return false;
                        }
                        module_locals += n;
                        if (module_locals > kMaxModuleLocals) {
                            error = "WebAssembly module local count exceeds limit";
                            return false;
                        }
                    }
                }
            }
        }
    }
    return true;
}

WasmImportContext* import_context(wasm_exec_env_t exec) {
    return static_cast<WasmImportContext*>(
        wasm_runtime_get_custom_data(wasm_runtime_get_module_inst(exec)));
}

std::optional<std::span<uint8_t>> guest_bytes(wasm_exec_env_t exec, uint64_t raw_offset,
                                              uint64_t raw_size, uint32_t limit) {
    if (raw_offset > std::numeric_limits<uint32_t>::max() ||
        raw_size > std::numeric_limits<uint32_t>::max()) {
        return std::nullopt;
    }
    auto* instance = wasm_runtime_get_module_inst(exec);
    auto* context = import_context(exec);
    const auto offset = static_cast<uint32_t>(raw_offset);
    const auto size = static_cast<uint32_t>(raw_size);
    if (size > limit || !context || size > context->remaining_bytes) return std::nullopt;
    if (size == 0) return std::span<uint8_t>{};
    if (!wasm_runtime_validate_app_addr(instance, offset, size)) return std::nullopt;
    auto* ptr = static_cast<uint8_t*>(wasm_runtime_addr_app_to_native(instance, offset));
    if (!ptr) return std::nullopt;
    context->remaining_bytes -= size;
    return std::span<uint8_t>(ptr, size);
}

} // namespace
} // namespace ark::runtime

#include "generated/idl_wasm_imports.generated.hpp"

namespace ark::runtime {
namespace {

class Interpreter {
public:
    Interpreter() {
        RuntimeInitArgs args{};
        args.mem_alloc_type = Alloc_With_Allocator;
        args.mem_alloc_option.allocator.malloc_func =
            reinterpret_cast<void*>(&wamr_bounded_malloc);
        args.mem_alloc_option.allocator.realloc_func =
            reinterpret_cast<void*>(&wamr_bounded_realloc);
        args.mem_alloc_option.allocator.free_func =
            reinterpret_cast<void*>(&wamr_bounded_free);
        args.running_mode = Mode_Interp;
        initialized = wasm_runtime_full_init(&args);
        if (initialized && !wasm_runtime_register_natives_raw(
                "ark", ark_wasm_imports, static_cast<uint32_t>(std::size(ark_wasm_imports)))) {
            wasm_runtime_destroy();
            initialized = false;
        }
    }
    ~Interpreter() {
        if (initialized) wasm_runtime_destroy();
    }

    bool initialized = false;
};

} // namespace

WasmModule::WasmModule(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}

WasmModule::~WasmModule() {
    if (exec_) wasm_runtime_destroy_exec_env(exec_);
    if (instance_) wasm_runtime_deinstantiate(instance_);
    if (module_) wasm_runtime_unload(module_);
}

bool WasmModule::instantiate(uint32_t max_pages, WasmImportContext& context, std::string& error) {
    if (bytes_.size() < kWasmHeader.size() ||
        !std::equal(kWasmHeader.begin(), kWasmHeader.end(), bytes_.begin())) {
        error = "Expected a WebAssembly v1 binary";
        return false;
    }
    if (!validate_wasm_sections(bytes_, error)) return false;

    static const Interpreter interpreter;
    if (!interpreter.initialized) {
        error = "Cannot initialize WebAssembly interpreter";
        return false;
    }

    std::array<char, 256> detail{};
    module_ = wasm_runtime_load(bytes_.data(), static_cast<uint32_t>(bytes_.size()),
                                detail.data(), static_cast<uint32_t>(detail.size()));
    if (!module_) {
        error = detail.data();
        return false;
    }
    const auto import_count = wasm_runtime_get_import_count(module_);
    for (int32_t idx = 0; idx < import_count; ++idx) {
        wasm_import_t import{};
        wasm_runtime_get_import_type(module_, idx, &import);
        if (import.kind != WASM_IMPORT_EXPORT_KIND_FUNC || !import.linked ||
            !import.module_name || std::string_view(import.module_name) != "ark") {
            error = "WebAssembly import is unavailable or has an invalid signature";
            return false;
        }
    }

    const InstantiationArgs options{kStackBytes, 0, max_pages};
    instance_ = wasm_runtime_instantiate_ex(module_, &options, detail.data(),
                                            static_cast<uint32_t>(detail.size()));
    if (!instance_) {
        error = detail.data();
        return false;
    }
    wasm_runtime_set_custom_data(instance_, &context);
    exec_ = wasm_runtime_create_exec_env(instance_, kStackBytes);
    if (!exec_) {
        error = "Cannot allocate WebAssembly execution stack";
        return false;
    }
    return true;
}

bool WasmModule::has_export(const char* name) const {
    return wasm_runtime_lookup_function(instance_, name) != nullptr;
}

bool WasmModule::initialize(uint32_t fuel, std::string& error) {
    const auto fn = wasm_runtime_lookup_function(instance_, "ark_init");
    if (!fn) return true;
    if (wasm_func_get_param_count(fn, instance_) != 0 ||
        wasm_func_get_result_count(fn, instance_) != 0) {
        error = "ark_init must have signature () -> void";
        return false;
    }
    uint32_t cell = 0;
    return invoke(fn, fuel, 0, &cell, error);
}

bool WasmModule::call_i32(std::string_view name, std::span<const uint32_t> args,
                          uint32_t fuel, uint32_t& result, bool& trapped, std::string& error) {
    std::array<uint32_t, 16> cells{};
    const auto fn = wasm_runtime_lookup_function(instance_, std::string(name).c_str());
    if (!fn || args.size() > cells.size() || wasm_func_get_param_count(fn, instance_) != args.size() ||
        wasm_func_get_result_count(fn, instance_) != 1) {
        error = "WebAssembly export requires i32 arguments and one i32 result";
        return false;
    }

    std::array<wasm_valkind_t, cells.size()> types{};
    wasm_valkind_t result_type{};
    wasm_func_get_param_types(fn, instance_, types.data());
    wasm_func_get_result_types(fn, instance_, &result_type);
    if (result_type != WASM_I32 ||
        std::any_of(types.begin(), types.begin() + args.size(),
                    [](auto kind) { return kind != WASM_I32; })) {
        error = "WebAssembly export requires i32 arguments and one i32 result";
        return false;
    }

    std::copy(args.begin(), args.end(), cells.begin());
    trapped = !invoke(fn, fuel, static_cast<uint32_t>(args.size()), cells.data(), error);
    if (trapped) return false;
    result = cells.front();
    return true;
}

bool WasmModule::invoke(wasm_function_inst_t fn, uint32_t fuel, uint32_t argc,
                        uint32_t* cells, std::string& error) {
    wasm_runtime_clear_exception(instance_);
    wasm_runtime_set_instruction_count_limit(exec_, fuel);
    if (wasm_runtime_call_wasm(exec_, fn, argc, cells)) return true;
    const char* reason = wasm_runtime_get_exception(instance_);
    error = reason ? reason : "WebAssembly callback failed";
    return false;
}

} // namespace ark::runtime
