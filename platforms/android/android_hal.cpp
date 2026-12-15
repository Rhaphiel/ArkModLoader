#include "android_hal.hpp"
#include "android_platform_bridge_jni.hpp"

#include <android/log.h>
#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "ark/core/aot_static_bridge.hpp"
#include "ark/core/arm64_trampoline.hpp"
#include "ark/core/trace_marker.hpp"

namespace ark::android {

namespace {

bool only_current_thread() noexcept {
    DIR* tasks = opendir("/proc/self/task");
    if (!tasks) return false;
    size_t count = 0;
    errno = 0;
    while (const auto* entry = readdir(tasks)) {
        if (entry->d_name[0] != '.' && ++count > 1) break;
    }
    const bool single = errno == 0 && count == 1;
    closedir(tasks);
    return single;
}

constexpr uint32_t kArkBridgeNote = 0x41524B42;

struct BridgeNote {
    uint64_t text_rva, text_size, data_rva, data_size;
};

std::optional<BridgeNote> read_bridge_note(const uint8_t* bytes, size_t size) {
    if (!bytes || size < sizeof(Elf64_Nhdr)) return std::nullopt;
    size_t off = 0;
    while (off + sizeof(Elf64_Nhdr) <= size) {
        Elf64_Nhdr header{};
        std::memcpy(&header, bytes + off, sizeof(header));
        off += sizeof(Elf64_Nhdr);
        const size_t name_aligned = (static_cast<size_t>(header.n_namesz) + 3u) & ~size_t{3};
        const size_t desc_aligned = (static_cast<size_t>(header.n_descsz) + 3u) & ~size_t{3};
        if (name_aligned > size - off || desc_aligned > size - off - name_aligned) break;
        if (header.n_type == kArkBridgeNote && header.n_namesz == 4 &&
            header.n_descsz == sizeof(BridgeNote) &&
            std::memcmp(bytes + off, "ARK", 4) == 0) {
            BridgeNote note{};
            std::memcpy(&note, bytes + off + name_aligned, sizeof(note));
            return note;
        }
        off += name_aligned + desc_aligned;
    }
    return std::nullopt;
}

struct MapsRegionProt {
    bool found = false;
    bool readable = false;
    bool writable = false;
    bool executable = false;

    [[nodiscard]] int non_writable_prot(int fallback) const noexcept {
        if (!found) return fallback;
        int prot = 0;
        if (readable) prot |= PROT_READ;
        if (executable) prot |= PROT_EXEC;
        return prot != 0 ? prot : fallback;
    }
};

MapsRegionProt query_maps_prot(uintptr_t address, size_t bytes) noexcept {
    MapsRegionProt result{};
    if (bytes == 0 || address > std::numeric_limits<uintptr_t>::max() - bytes) return result;
    std::unique_ptr<std::FILE, decltype(&std::fclose)> maps(std::fopen("/proc/self/maps", "r"), &std::fclose);
    if (!maps) return result;

    const uint64_t target_start = static_cast<uint64_t>(address);
    const uint64_t target_end = target_start + static_cast<uint64_t>(bytes);
    uint64_t covered = target_start;
    bool all_read = true;
    bool all_write = true;
    bool all_exec = true;

    char line[8192];
    while (std::fgets(line, sizeof(line), maps.get())) {
        unsigned long long start = 0, end = 0;
        char perms[5]{};
        if (std::sscanf(line, "%llx-%llx %4s", &start, &end, perms) != 3) continue;
        if (end <= covered) continue;
        if (start > covered) return {};
        all_read = all_read && (perms[0] == 'r');
        all_write = all_write && (perms[1] == 'w');
        all_exec = all_exec && (perms[2] == 'x');
        covered = std::min<uint64_t>(end, target_end);
        if (covered >= target_end) {
            result.found = true;
            result.readable = all_read;
            result.writable = all_write;
            result.executable = all_exec;
            return result;
        }
    }
    return {};
}

std::string bytes_to_hex(const uint8_t* bytes, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(bytes[i] >> 4) & 0xF]);
        out.push_back(kHex[bytes[i] & 0xF]);
    }
    return out;
}

std::string parse_gnu_build_id(const uint8_t* note_base, size_t note_size) {
    size_t off = 0;
    while (off + sizeof(Elf64_Nhdr) <= note_size) {
        Elf64_Nhdr nhdr{};
        std::memcpy(&nhdr, note_base + off, sizeof(nhdr));
        off += sizeof(Elf64_Nhdr);
        const size_t name_aligned = (static_cast<size_t>(nhdr.n_namesz) + 3u) & ~size_t{3};
        const size_t desc_aligned = (static_cast<size_t>(nhdr.n_descsz) + 3u) & ~size_t{3};
        if (name_aligned > note_size - off || desc_aligned > note_size - off - name_aligned) break;

        const char* name_ptr = reinterpret_cast<const char*>(note_base + off);
        const uint8_t* desc_ptr = note_base + off + name_aligned;
        if (nhdr.n_type == NT_GNU_BUILD_ID && nhdr.n_namesz == 4 &&
            nhdr.n_descsz > 0 && nhdr.n_descsz <= 32 && std::memcmp(name_ptr, "GNU", 4) == 0) {
            return bytes_to_hex(desc_ptr, nhdr.n_descsz);
        }
        off += name_aligned + desc_aligned;
    }
    return {};
}

// Android may map a stored APK member directly. Use the backing file offset from
// the process map for that load segment, whether the backing file is the APK or
// an extracted .so. Never read from its execute-only virtual address.
class ReadOnlyLoadSegment {
public:
    ReadOnlyLoadSegment() = default;
    ReadOnlyLoadSegment(const ReadOnlyLoadSegment&) = delete;
    ReadOnlyLoadSegment& operator=(const ReadOnlyLoadSegment&) = delete;
    ~ReadOnlyLoadSegment() {
        if (mapping_ != MAP_FAILED) munmap(mapping_, mapping_size_);
    }

    const uint8_t* map(std::string_view loaded_name, uintptr_t address, size_t bytes) {
        if (bytes == 0 || address > std::numeric_limits<uintptr_t>::max() - bytes) return nullptr;
        const std::string file(loaded_name.substr(0, loaded_name.find("!/")));
        const bool require_exact_path = !file.empty() && file.front() == '/';
        std::unique_ptr<std::FILE, decltype(&std::fclose)> maps(std::fopen("/proc/self/maps", "r"), &std::fclose);
        if (!maps) return nullptr;

        char line[8192];
        while (std::fgets(line, sizeof(line), maps.get())) {
            unsigned long long start = 0, end = 0, offset = 0, inode = 0;
            int path_pos = 0;
            if (std::sscanf(line, "%llx-%llx %*4s %llx %*s %llu %n",
                            &start, &end, &offset, &inode, &path_pos) != 4 ||
                path_pos == 0 || address < start || address >= end || inode == 0) {
                continue;
            }
            if (static_cast<uint64_t>(bytes) > static_cast<uint64_t>(end) - static_cast<uint64_t>(address)) {
                return nullptr;
            }
            std::string_view path(line + path_pos);
            while (!path.empty() && (path.back() == '\n' || path.back() == '\r')) path.remove_suffix(1);
            if (path.empty() || path.front() != '/') return nullptr;
            if (require_exact_path && path != file) {
                struct stat expected_st{};
                if (stat(file.c_str(), &expected_st) != 0 || expected_st.st_ino != inode) {
                    return nullptr;
                }
            }

            const std::string backing_path(path);
            const auto delta = static_cast<size_t>(address - start);
            if (bytes > std::numeric_limits<size_t>::max() - delta) return nullptr;
            const size_t map_size = delta + bytes;
            const int fd = open(backing_path.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0) return nullptr;
            struct stat st{};
            if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && inode == st.st_ino && st.st_size >= 0 &&
                offset <= static_cast<uint64_t>(st.st_size) &&
                map_size <= static_cast<uint64_t>(st.st_size) - offset) {
                mapping_ = mmap(nullptr, map_size, PROT_READ, MAP_PRIVATE, fd, static_cast<off_t>(offset));
                mapping_size_ = map_size;
            }
            close(fd);
            return mapping_ == MAP_FAILED ? nullptr : static_cast<const uint8_t*>(mapping_) + delta;
        }
        return nullptr;
    }

    const uint8_t* map_any_backing_file(uintptr_t address, size_t bytes) {
        return map({}, address, bytes);
    }

private:
    void* mapping_ = MAP_FAILED;
    size_t mapping_size_ = 0;
};

class AndroidElfBinaryImage final : public core::IBinaryImage {
public:
    explicit AndroidElfBinaryImage(std::string target_soname)
        : target_soname_(std::move(target_soname)) {
        discover();
    }

    ~AndroidElfBinaryImage() override {
        if (dl_handle_) {
            dlclose(dl_handle_);
        }
    }

    std::string image_name() const override { return resolved_name_.empty() ? target_soname_ : resolved_name_; }
    std::string build_id() const override { return build_id_; }
    uintptr_t base_address() const override { return base_addr_; }
    bool supports_native_game_abi() const noexcept override { return base_addr_ != 0 && !invalid_bridge_; }
    core::StaticBridgeTable* aot_bridge() const noexcept override {
        return static_bridge_ && static_bridge_->valid() ? static_bridge_.get() : nullptr;
    }

    core::StaticBridgeTable* aot_bridge_for_address(uintptr_t address) const override {
        if (const auto* provider = provider_image_for_address(address)) return provider->aot_bridge();
        return aot_bridge();
    }

    bool read_pristine_code(uintptr_t address, uint8_t* bytes, size_t length) const override {
        if (!IBinaryImage::read_pristine_code(address, bytes, length)) {
            const auto* provider = provider_image_for_address(address);
            return provider && provider->read_pristine_code(address, bytes, length);
        }
        if (const auto* bridge = aot_bridge()) bridge->overlay_pristine_code(address, bytes, length);
        return true;
    }

    std::optional<uint32_t> read_effective_code_word(uintptr_t address) const override {
        if (const auto* bridge = aot_bridge_for_address(address)) {
            if (auto word = bridge->read_effective_code_word(address)) return word;
        }
        if (auto word = IBinaryImage::read_effective_code_word(address)) return word;
        const auto* provider = provider_image_for_address(address);
        return provider ? provider->read_effective_code_word(address) : std::nullopt;
    }

    std::optional<core::SectionView> text_section() const override {
        return text_.valid() ? std::optional<core::SectionView>(text_) : std::nullopt;
    }

    std::optional<core::SectionView> rodata_section() const override {
        return rodata_.valid() ? std::optional<core::SectionView>(rodata_) : std::nullopt;
    }

    std::optional<core::SectionView> relro_section() const override {
        return relro_.valid() ? std::optional<core::SectionView>(relro_) : std::nullopt;
    }

    void* find_exported_symbol(std::string_view symbol_name) const override {
        std::string sym(symbol_name);
        if (dl_handle_) {
            if (void* p = dlsym(dl_handle_, sym.c_str())) return p;
        }
        return dlsym(RTLD_DEFAULT, sym.c_str());
    }

    uintptr_t find_module_base(std::string_view module_name) const override {
        if (module_name.empty() || image_name().find(module_name) != std::string::npos) {
            return base_addr_;
        }
        struct BaseQuery {
            std::string_view needle;
            uintptr_t base = 0;
        } q{module_name, 0};
        dl_iterate_phdr(
            [](struct dl_phdr_info* info, size_t /*size*/, void* data) -> int {
                auto* bq = static_cast<BaseQuery*>(data);
                if (!info || !info->dlpi_name) return 0;
                if (std::string_view(info->dlpi_name).find(bq->needle) != std::string_view::npos) {
                    bq->base = static_cast<uintptr_t>(info->dlpi_addr);
                    return 1;
                }
                return 0;
            },
            &q);
        return q.base;
    }

    void* find_module_symbol(std::string_view module_name,
                             std::string_view symbol_name) const override {
        if (symbol_name.empty()) return nullptr;
        if (module_name.empty() || image_name().find(module_name) != std::string::npos) {
            return find_exported_symbol(symbol_name);
        }
        std::string mod(module_name);
        std::string sym(symbol_name);
        void* handle = dlopen(mod.c_str(), RTLD_NOLOAD | RTLD_NOW);
        if (!handle) {
            // Try matching full path from already-loaded phdrs
            struct PathQuery {
                std::string_view needle;
                std::string full_name;
            } pq{module_name, {}};
            dl_iterate_phdr(
                [](struct dl_phdr_info* info, size_t /*size*/, void* data) -> int {
                    auto* q = static_cast<PathQuery*>(data);
                    if (!info || !info->dlpi_name) return 0;
                    if (std::string_view(info->dlpi_name).find(q->needle) != std::string_view::npos) {
                        q->full_name = info->dlpi_name;
                        return 1;
                    }
                    return 0;
                },
                &pq);
            if (!pq.full_name.empty()) {
                handle = dlopen(pq.full_name.c_str(), RTLD_NOLOAD | RTLD_NOW);
            }
        }
        if (!handle) return nullptr;
        void* sym_ptr = dlsym(handle, sym.c_str());
        dlclose(handle);
        return sym_ptr;
    }

    std::optional<uintptr_t> read_relro_pointer(uintptr_t slot_vaddr) const override {
        if (!relro_.contains_vaddr(slot_vaddr) ||
            sizeof(uintptr_t) > relro_.size - (slot_vaddr - relro_.vaddr)) {
            return std::nullopt;
        }
        uintptr_t val = 0;
        std::memcpy(&val, relro_.vaddr_to_ptr(slot_vaddr), sizeof(val));
        return val;
    }

private:
    const AndroidElfBinaryImage* provider_image_for_address(uintptr_t address) const {
        constexpr std::string_view soname = "libfmodProvider.so";
        if (target_soname_ == soname || text_.contains_vaddr(address)) return nullptr;
        Dl_info info{};
        if (!dladdr(reinterpret_cast<const void*>(address), &info) || !info.dli_fname) return nullptr;
        const std::string_view path(info.dli_fname);
        if (path != soname && !path.ends_with("/libfmodProvider.so")) return nullptr;
        std::call_once(provider_image_once_, [this, soname] {
            provider_image_ = std::make_unique<AndroidElfBinaryImage>(std::string(soname));
        });
        return provider_image_->base_address() == reinterpret_cast<uintptr_t>(info.dli_fbase)
            ? provider_image_.get() : nullptr;
    }

    struct PhdrQuery {
        std::string_view needle;
        bool found = false;
        std::string full_name;
        uintptr_t base = 0;
        uintptr_t rx_start = 0, rx_end = 0;
        size_t rx_file_size = 0;
        bool rx_readable = false;
        uintptr_t ro_start = 0, ro_end = 0;
        uintptr_t eh_start = 0, eh_end = 0;
        uintptr_t relro_start = 0, relro_end = 0;
        std::vector<std::pair<uintptr_t, uintptr_t>> readable_loads;
        std::vector<std::pair<uintptr_t, uintptr_t>> notes;
        std::vector<Elf64_Phdr> loads;
        std::optional<BridgeNote> bridge;

        [[nodiscard]] bool readable(uintptr_t start, uintptr_t end) const {
            return std::ranges::any_of(readable_loads, [&](const auto& range) {
                return start >= range.first && end <= range.second;
            });
        }
    };

    static int phdr_callback(struct dl_phdr_info* info, size_t /*size*/, void* data) {
        auto* q = static_cast<PhdrQuery*>(data);
        if (!info || !info->dlpi_name) return 0;

        std::string_view name(info->dlpi_name);
        if (name.find(q->needle) == std::string_view::npos) return 0;

        q->found = true;
        q->full_name = std::string(name);
        q->base = static_cast<uintptr_t>(info->dlpi_addr);

        for (Elf64_Half i = 0; i < info->dlpi_phnum; ++i) {
            const auto& ph = info->dlpi_phdr[i];
            const uintptr_t seg_start = q->base + static_cast<uintptr_t>(ph.p_vaddr);
            const uintptr_t seg_end = seg_start + static_cast<uintptr_t>(ph.p_memsz);

            if (ph.p_type == PT_LOAD) {
                q->loads.push_back(ph);
                if ((ph.p_flags & PF_R) != 0) q->readable_loads.emplace_back(seg_start, seg_end);
                if ((ph.p_flags & (PF_W | PF_X)) == 0 && (ph.p_flags & PF_R) != 0) {
                    q->ro_start = seg_start;
                    q->ro_end = seg_end;
                }
            } else if (ph.p_type == PT_GNU_RELRO) {
                q->relro_start = seg_start;
                q->relro_end = seg_end;
            } else if (ph.p_type == PT_GNU_EH_FRAME) {
                q->eh_start = seg_start;
                q->eh_end = seg_end;
            } else if (ph.p_type == PT_NOTE && seg_end > seg_start) {
                q->notes.emplace_back(seg_start, seg_end);
            }
        }
        for (const auto& [start, end] : q->notes) {
            if (q->readable(start, end)) {
                if (auto bridge = read_bridge_note(reinterpret_cast<const uint8_t*>(start), end - start)) {
                    q->bridge = bridge;
                }
            }
        }
        for (const auto& ph : q->loads) {
            if ((ph.p_flags & PF_X) == 0 || (q->bridge && ph.p_vaddr == q->bridge->text_rva)) continue;
            q->rx_start = q->base + ph.p_vaddr;
            q->rx_end = q->rx_start + ph.p_memsz;
            q->rx_file_size = static_cast<size_t>(std::min(ph.p_filesz, ph.p_memsz));
            q->rx_readable = (ph.p_flags & PF_R) != 0;
        }
        return 1; // Stop iteration
    }

    void discover() {
        PhdrQuery q;
        q.needle = target_soname_;
        dl_iterate_phdr(&AndroidElfBinaryImage::phdr_callback, &q);
        if (!q.found) return;

        resolved_name_ = q.full_name;
        base_addr_ = q.base;
        dl_handle_ = dlopen(resolved_name_.c_str(), RTLD_NOLOAD | RTLD_NOW);

        const uint8_t* text_bytes = nullptr;
        const bool read_mapped_text = q.rx_readable;
        const size_t text_size = read_mapped_text ? q.rx_end - q.rx_start : q.rx_file_size;
        if (q.rx_start != 0 && text_size != 0) {
            text_bytes = read_mapped_text ? reinterpret_cast<const uint8_t*>(q.rx_start)
                                          : xom_text_.map(resolved_name_, q.rx_start, text_size);
        }
        const auto rx_section = [&](std::string name, uintptr_t start, uintptr_t end) {
            if (!text_bytes || start < q.rx_start || start >= end || end - q.rx_start > text_size) {
                return core::SectionView{};
            }
            return core::SectionView{std::move(name), start, text_bytes + (start - q.rx_start), end - start};
        };
        for (const auto& [start, end] : q.notes) {
            const auto note = rx_section(".note", start, end);
            const auto* bytes = q.readable(start, end) ? reinterpret_cast<const uint8_t*>(start) : note.data;
            if (bytes) build_id_ = parse_gnu_build_id(bytes, end - start);
            if (!build_id_.empty()) break;
        }
        if (q.bridge) {
            const auto& note = *q.bridge;
            const auto mapped = [&](uint64_t rva, uint64_t size, uint32_t flags) {
                return size && rva <= UINTPTR_MAX - base_addr_ && size <= UINTPTR_MAX - base_addr_ - rva &&
                       std::ranges::any_of(q.loads, [&](const Elf64_Phdr& ph) {
                           return ph.p_vaddr == rva && ph.p_filesz >= size && ph.p_memsz >= size &&
                                  ph.p_align >= 0x4000 && (ph.p_flags & (PF_R | PF_W | PF_X)) == flags;
                       });
            };
            invalid_bridge_ = true;
            if (!build_id_.empty() && mapped(note.text_rva, note.text_size, PF_R | PF_X) &&
                mapped(note.data_rva, note.data_size, PF_R | PF_W)) {
                auto bridge = std::make_unique<core::StaticBridgeTable>();
                auto* bytes = reinterpret_cast<void*>(base_addr_ + note.data_rva);
                if (bridge->bind(base_addr_, bytes, note.data_size, build_id_, core::kStaticBridgeElf) &&
                    bridge->text_rva() == note.text_rva && bridge->text_size() == note.text_size) {
                    static_bridge_ = std::move(bridge);
                    invalid_bridge_ = false;
                    set_android_static_bridge_active(true);
                }
            }
        }

        const uintptr_t text_end = q.rx_start + text_size;
        // Handle LLD single-RX segment layout (where .rodata precedes .eh_frame_hdr and .text follows it)
        if (q.ro_start != 0 && q.ro_end > q.ro_start) {
            rodata_ = core::SectionView{
                ".rodata", q.ro_start,
                reinterpret_cast<const uint8_t*>(q.ro_start),
                static_cast<size_t>(q.ro_end - q.ro_start)};
            text_ = rx_section(".text", q.rx_start, text_end);
        } else if (q.rx_start != 0 && q.eh_start > q.rx_start && q.eh_end < text_end) {
            rodata_ = rx_section(".rodata", q.rx_start, q.eh_start);
            text_ = rx_section(".text", q.eh_end, text_end);
        } else if (q.rx_start != 0 && q.rx_end > q.rx_start) {
            rodata_ = rx_section(".rodata", q.rx_start, text_end);
            text_ = rx_section(".text", q.rx_start, text_end);
        }

        // LLD may round PT_GNU_RELRO.p_memsz up to the page boundary past the
        // covering PT_LOAD.p_memsz when no explicit .relro_padding section is
        // emitted. Clamp to the covering readable PT_LOAD so RTTI / vtable
        // scanning stays strictly within the mapped RELRO content.
        if (q.relro_start != 0 && q.relro_end > q.relro_start) {
            for (const auto& [load_start, load_end] : q.readable_loads) {
                if (q.relro_start >= load_start && q.relro_start < load_end) {
                    const uintptr_t clamped_end = std::min(q.relro_end, load_end);
                    if (clamped_end > q.relro_start) {
                        relro_ = core::SectionView{
                            ".data.rel.ro", q.relro_start,
                            reinterpret_cast<const uint8_t*>(q.relro_start),
                            static_cast<size_t>(clamped_end - q.relro_start)};
                    }
                    break;
                }
            }
        }
    }

    std::string target_soname_;
    std::string resolved_name_;
    std::string build_id_;
    uintptr_t base_addr_ = 0;
    std::unique_ptr<core::StaticBridgeTable> static_bridge_;
    mutable std::once_flag provider_image_once_;
    mutable std::unique_ptr<AndroidElfBinaryImage> provider_image_;
    bool invalid_bridge_ = false;
    void* dl_handle_ = nullptr;
    ReadOnlyLoadSegment xom_text_;
    core::SectionView rodata_;
    core::SectionView text_;
    core::SectionView relro_;
};

class AndroidHookBackend final : public core::IHookBackend {
public:
    explicit AndroidHookBackend(const core::IBinaryImage* image = nullptr,
                                std::shared_ptr<std::atomic<bool>> dynamic_inline_gate = nullptr)
        : image_(image), dynamic_inline_gate_(std::move(dynamic_inline_gate)) {}

    ~AndroidHookBackend() override {
        for (void* page : trampoline_pages_) {
            if (page && page != MAP_FAILED) {
                munmap(page, page_size_);
            }
        }
    }

    bool supports_strategy(core::HookStrategy strategy) const noexcept override {
        return strategy == core::HookStrategy::ShadowVTable ||
               strategy == core::HookStrategy::VTableSlot ||
               strategy == core::HookStrategy::GotPlt ||
               (strategy == core::HookStrategy::InlineCode &&
                ((image_ && image_->aot_bridge()) || dynamic_inline_allowed()));
    }

    core::HookHandle hook_vtable_slot(void** vtable_slot_addr, void* replacement_fn) override {
        if (!vtable_slot_addr || !replacement_fn) return {};
        std::lock_guard lock(mutex_);

        void* original = __atomic_load_n(vtable_slot_addr, __ATOMIC_ACQUIRE);
        if (!write_vtable_slot_locked(vtable_slot_addr, replacement_fn)) {
            return {};
        }

        const uint64_t id = next_id_++;
        HookRecord rec;
        rec.strategy = core::HookStrategy::VTableSlot;
        rec.slot = vtable_slot_addr;
        rec.original = original;
        records_.emplace(id, rec);
        return core::HookHandle{id, core::HookStrategy::VTableSlot, original};
    }

    bool patch_vtable_slot_value(void** vtable_slot_addr, void* new_fn) override {
        if (!vtable_slot_addr || !new_fn) return false;
        std::lock_guard lock(mutex_);
        return write_vtable_slot_locked(vtable_slot_addr, new_fn);
    }

    bool replace_code_words(std::span<const core::CodeWordChange> changes) override {
        if (changes.empty() || !page_size_) return false;
        std::lock_guard lock(mutex_);
        if (auto* bridge = image_ ? image_->aot_bridge() : nullptr) {
            const size_t covered = std::ranges::count_if(changes, [&](const auto& change) {
                return bridge->read_effective_code_word(change.address).has_value();
            });
            if (covered != 0) return covered == changes.size() && bridge->replace_code_words(changes);
        }
        if (!dynamic_inline_allowed() || !only_current_thread()) return false;
        const uintptr_t self_page =
            reinterpret_cast<uintptr_t>(&replace_code_words_self_anchor) & ~(static_cast<uintptr_t>(page_size_) - 1u);
        std::vector<std::pair<uintptr_t, int>> pages;
        pages.reserve(changes.size());
        for (const auto& change : changes) {
            if ((change.address & 3u) != 0) return false;
            uint32_t current_word = 0;
            if (!read_target_prologue(reinterpret_cast<void*>(change.address),
                                      reinterpret_cast<uint8_t*>(&current_word),
                                      sizeof(current_word)) ||
                current_word != change.expected) {
                return false;
            }
            const uintptr_t page = change.address & ~(static_cast<uintptr_t>(page_size_) - 1u);
            if (page == self_page) return false;
            const bool seen = std::any_of(pages.begin(), pages.end(),
                                          [page](const auto& entry) { return entry.first == page; });
            if (!seen) {
                const auto info = query_maps_prot(page, page_size_);
                pages.emplace_back(page, info.non_writable_prot(PROT_READ | PROT_EXEC));
            }
        }

        size_t writable = 0;
        for (const auto& [page, _] : pages) {
            if (mprotect(reinterpret_cast<void*>(page), page_size_, PROT_READ | PROT_WRITE) != 0) break;
            ++writable;
        }
        const bool ready = writable == pages.size();
        bool matched = ready;
        if (ready) {
            for (const auto& change : changes) {
                const uint32_t live =
                    __atomic_load_n(reinterpret_cast<const uint32_t*>(change.address), __ATOMIC_ACQUIRE);
                if (live != change.expected) {
                    matched = false;
                    break;
                }
            }
            if (matched) {
                for (const auto& change : changes) {
                    __atomic_store_n(reinterpret_cast<uint32_t*>(change.address),
                                     change.replacement, __ATOMIC_RELEASE);
                    auto* first = reinterpret_cast<char*>(change.address);
                    __builtin___clear_cache(first, first + sizeof(uint32_t));
                }
            }
        }
        bool all_restored = true;
        for (size_t i = 0; i < writable; ++i) {
            if (mprotect(reinterpret_cast<void*>(pages[i].first), page_size_, pages[i].second) != 0) {
                all_restored = false;
            }
        }
        if (matched) {
            for (const auto& change : changes) {
                auto* first = reinterpret_cast<char*>(change.address);
                __builtin___clear_cache(first, first + sizeof(uint32_t));
            }
        }
        return matched && all_restored;
    }

    core::HookHandle hook_inline_indirect(void* target_fn, std::atomic<void*>* head_slot) override {
        if (!target_fn || !head_slot) return {};
        const uintptr_t target_addr = reinterpret_cast<uintptr_t>(target_fn);
        if ((target_addr & 3u) != 0) return {};

        std::lock_guard lock(mutex_);
        if (has_inline_conflict_locked(target_addr)) return {};
        if (auto* bridge = image_ ? image_->aot_bridge_for_address(target_addr) : nullptr) {
            if (bridge->covers_inline(target_addr)) return install_bridge_hook(*bridge, target_fn, head_slot);
            if (overlaps_bridge(*bridge, target_addr)) return {};
        }
        if (!dynamic_inline_allowed()) return {};

        uint8_t orig_bytes[core::Arm64TrampolineBuilder::kPatchBytes]{};
        if (!read_target_prologue(target_fn, orig_bytes, sizeof(orig_bytes))) return {};

        constexpr size_t kSlotSize = core::Arm64TrampolineBuilder::kMaxTrampolineBytes;
        constexpr size_t kPairBytes = kSlotSize + core::Arm64TrampolineBuilder::kIndirectDispatchBytes;
        if (kPairBytes > page_size_) return {};

        // Stage 1 (RW): allocate a fresh anonymous page, populate both the relocated trampoline
        // and the indirect dispatch stub (referencing `head_slot` in independent RW data memory),
        // flush caches, then Stage 2 (one-way RX): freeze the page permanently. Frozen active
        // trampoline pages are never remapped writable again.
        void* page_mem = mmap(nullptr, page_size_,
                              PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (page_mem == MAP_FAILED) return {};

        auto* page_bytes = static_cast<uint8_t*>(page_mem);
        void* tramp_mem = page_bytes;
        void* stub_mem = page_bytes + kSlotSize;

        const auto built = core::Arm64TrampolineBuilder::build(
            static_cast<uint64_t>(target_addr),
            orig_bytes,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tramp_mem)));
        if (!built.ok || built.trampoline_code.empty() || built.trampoline_code.size() > kSlotSize) {
            munmap(page_mem, page_size_);
            return {};
        }

        std::memcpy(tramp_mem, built.trampoline_code.data(), built.trampoline_code.size());

        uint8_t stub[core::Arm64TrampolineBuilder::kIndirectDispatchBytes]{};
        core::Arm64TrampolineBuilder::encode_indirect_dispatch(
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(head_slot)), stub);
        std::memcpy(stub_mem, stub, sizeof(stub));

        if (!freeze_trampoline_page(page_mem, kPairBytes)) {
            munmap(page_mem, page_size_);
            return {};
        }

        // Publish the original trampoline BEFORE patching target_fn so concurrent callers are race-free.
        head_slot->store(tramp_mem, std::memory_order_release);

        uint8_t patch[core::Arm64TrampolineBuilder::kPatchBytes]{};
        core::Arm64TrampolineBuilder::encode_abs_jump(
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(stub_mem)), patch);

        bool bytes_written = false;
        if (!patch_code_bytes(target_fn, patch, sizeof(patch), &bytes_written)) {
            if (bytes_written) {
                trampoline_pages_.push_back(page_mem);
            } else {
                munmap(page_mem, page_size_);
            }
            return {};
        }

        trampoline_pages_.push_back(page_mem);
        const uint64_t id = next_id_++;
        HookRecord rec;
        rec.strategy = core::HookStrategy::InlineCode;
        rec.inline_target = target_fn;
        rec.trampoline = tramp_mem;
        std::memcpy(rec.saved_bytes.data(), orig_bytes, sizeof(orig_bytes));
        records_.emplace(id, rec);
        return core::HookHandle{id, core::HookStrategy::InlineCode, tramp_mem};
    }

    core::HookHandle hook_inline(void* target_fn, void* replacement_fn) override {
        if (!target_fn || !replacement_fn) return {};
        const uintptr_t target_addr = reinterpret_cast<uintptr_t>(target_fn);
        if ((target_addr & 3u) != 0) return {};

        std::lock_guard lock(mutex_);
        if (has_inline_conflict_locked(target_addr)) return {};
        if (auto* bridge = image_ ? image_->aot_bridge_for_address(target_addr) : nullptr) {
            if (bridge->covers_inline(target_addr)) {
                auto slot = std::make_unique<std::atomic<void*>>(nullptr);
                auto* head = slot.get();
                owned_bridge_slots_.push_back(std::move(slot));
                const auto handle = install_bridge_hook(*bridge, target_fn, head);
                if (handle.id) head->store(replacement_fn, std::memory_order_release);
                else owned_bridge_slots_.pop_back();
                return handle;
            }
            if (overlaps_bridge(*bridge, target_addr)) return {};
        }
        if (!dynamic_inline_allowed()) return {};

        uint8_t orig_bytes[core::Arm64TrampolineBuilder::kPatchBytes]{};
        if (!read_target_prologue(target_fn, orig_bytes, sizeof(orig_bytes))) return {};

        constexpr size_t kSlotSize = core::Arm64TrampolineBuilder::kMaxTrampolineBytes;
        if (kSlotSize > page_size_) return {};

        void* page_mem = mmap(nullptr, page_size_,
                              PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (page_mem == MAP_FAILED) return {};

        void* tramp_mem = page_mem;
        const auto built = core::Arm64TrampolineBuilder::build(
            static_cast<uint64_t>(target_addr),
            orig_bytes,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tramp_mem)));
        if (!built.ok || built.trampoline_code.empty() || built.trampoline_code.size() > kSlotSize) {
            munmap(page_mem, page_size_);
            return {};
        }

        std::memcpy(tramp_mem, built.trampoline_code.data(), built.trampoline_code.size());
        if (!freeze_trampoline_page(page_mem, built.trampoline_code.size())) {
            munmap(page_mem, page_size_);
            return {};
        }

        uint8_t patch[core::Arm64TrampolineBuilder::kPatchBytes]{};
        core::Arm64TrampolineBuilder::encode_abs_jump(
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(replacement_fn)), patch);

        bool bytes_written = false;
        if (!patch_code_bytes(target_fn, patch, sizeof(patch), &bytes_written)) {
            if (bytes_written) {
                trampoline_pages_.push_back(page_mem);
            } else {
                munmap(page_mem, page_size_);
            }
            return {};
        }

        trampoline_pages_.push_back(page_mem);
        const uint64_t id = next_id_++;
        HookRecord rec;
        rec.strategy = core::HookStrategy::InlineCode;
        rec.inline_target = target_fn;
        rec.trampoline = tramp_mem;
        std::memcpy(rec.saved_bytes.data(), orig_bytes, sizeof(orig_bytes));
        records_.emplace(id, rec);
        return core::HookHandle{id, core::HookStrategy::InlineCode, tramp_mem};
    }

    bool unhook(const core::HookHandle& handle) override {
        std::lock_guard lock(mutex_);
        auto it = records_.find(handle.id);
        if (it == records_.end()) return false;

        if (it->second.strategy == core::HookStrategy::VTableSlot) {
            if (!write_vtable_slot_locked(it->second.slot, it->second.original)) {
                return false;
            }
        } else if (it->second.strategy == core::HookStrategy::InlineCode) {
            if (it->second.bridge) {
                if (!it->second.bridge->clear_inline_slot(it->second.inline_target)) return false;
            } else {
                if (!patch_code_bytes(it->second.inline_target,
                                      it->second.saved_bytes.data(),
                                      it->second.saved_bytes.size())) {
                    return false;
                }
            }
        }
        records_.erase(it);
        return true;
    }

private:
    bool has_inline_conflict_locked(uintptr_t target_addr) const noexcept {
        constexpr uintptr_t kLen = core::Arm64TrampolineBuilder::kPatchBytes;
        if (target_addr > std::numeric_limits<uintptr_t>::max() - kLen) return true;
        const uintptr_t target_end = target_addr + kLen;
        for (const auto& [_, rec] : records_) {
            if (rec.strategy != core::HookStrategy::InlineCode || !rec.inline_target) continue;
            const uintptr_t rec_addr = reinterpret_cast<uintptr_t>(rec.inline_target);
            const uintptr_t rec_end = rec_addr + kLen;
            if (target_addr < rec_end && rec_addr < target_end) return true;
        }
        return false;
    }

    static bool overlaps_bridge(const core::StaticBridgeTable& bridge, uintptr_t start) {
        for (size_t offset = 0; offset < core::Arm64TrampolineBuilder::kPatchBytes; offset += 4) {
            if (bridge.read_effective_code_word(start + offset)) return true;
        }
        return false;
    }

    core::HookHandle install_bridge_hook(core::StaticBridgeTable& bridge, void* target,
                                        std::atomic<void*>* head) {
        if (has_inline_conflict_locked(reinterpret_cast<uintptr_t>(target))) return {};
        const auto trampoline = bridge.install_inline_indirect(target, head);
        if (!trampoline) return {};
        const uint64_t id = next_id_++;
        HookRecord record;
        record.strategy = core::HookStrategy::InlineCode;
        record.inline_target = target;
        record.trampoline = *trampoline;
        record.bridge = &bridge;
        records_.emplace(id, record);
        return {id, core::HookStrategy::InlineCode, *trampoline};
    }

    static void replace_code_words_self_anchor() noexcept {}

    bool read_target_prologue(void* target_fn, uint8_t* out, size_t len) const noexcept {
        if (!target_fn || !out || len == 0) return false;
        const uintptr_t addr = reinterpret_cast<uintptr_t>(target_fn);
        if (image_ && image_->read_pristine_code(addr, out, len)) {
            return true;
        }
        ReadOnlyLoadSegment backing;
        if (const uint8_t* mapped = backing.map_any_backing_file(addr, len)) {
            std::memcpy(out, mapped, len);
            return true;
        }
        const auto region = query_maps_prot(addr, len);
        if (!region.found || !region.readable) {
            return false;
        }
        std::memcpy(out, target_fn, len);
        return true;
    }

    bool dynamic_inline_allowed() const noexcept {
#if defined(ARK_DEBUG_ALLOW_DYNAMIC_TEXT_PATCH)
        return dynamic_inline_gate_ && dynamic_inline_gate_->load(std::memory_order_acquire);
#else
        return false;
#endif
    }

    bool freeze_trampoline_page(void* page_mem, size_t used_bytes) const noexcept {
        if (!page_mem || used_bytes == 0 || used_bytes > page_size_) return false;
        auto* first = static_cast<char*>(page_mem);
        __builtin___clear_cache(first, first + used_bytes);
        if (mprotect(page_mem, page_size_, PROT_READ | PROT_EXEC) != 0) {
            __android_log_print(ANDROID_LOG_WARN, "ArkModLoader/HookBackend",
                                "freeze_trampoline_page: mprotect(RX) failed addr=%p errno=%d",
                                page_mem, errno);
            return false;
        }
        __builtin___clear_cache(first, first + used_bytes);
        return true;
    }

    bool write_vtable_slot_locked(void** vtable_slot_addr, void* value) const noexcept {
        const size_t ps = page_size();
        const uintptr_t addr = reinterpret_cast<uintptr_t>(vtable_slot_addr);
        if (ps == 0 || addr > std::numeric_limits<uintptr_t>::max() - sizeof(void*)) return false;
        const auto region = query_maps_prot(addr, sizeof(void*));
        if (region.found && region.writable) {
            __atomic_store_n(vtable_slot_addr, value, __ATOMIC_RELEASE);
            return true;
        }
        const bool restore_ro = region.found
            ? !region.writable
            : (image_ && image_->relro_section() && image_->relro_section()->contains_vaddr(addr));
        const uintptr_t page_start = addr & ~(static_cast<uintptr_t>(ps) - 1u);
        if (mprotect(reinterpret_cast<void*>(page_start), ps, PROT_READ | PROT_WRITE) != 0) {
            return false;
        }
        __atomic_store_n(vtable_slot_addr, value, __ATOMIC_RELEASE);
        if (restore_ro) {
            (void)mprotect(reinterpret_cast<void*>(page_start), ps, region.non_writable_prot(PROT_READ));
        }
        return true;
    }

    size_t page_size() const noexcept {
        return page_size_;
    }

    bool patch_code_bytes(void* target, const uint8_t* bytes, size_t len, bool* out_written = nullptr) const noexcept {
        if (out_written) *out_written = false;
        const size_t ps = page_size();
        if (!target || !bytes || len == 0 || ps == 0 || !only_current_thread()) return false;
        const uintptr_t start = reinterpret_cast<uintptr_t>(target);
        if (start % alignof(uint32_t) != 0) return false;
        if (start > std::numeric_limits<uintptr_t>::max() - len - ps) return false;
        const uintptr_t page_begin = start & ~(static_cast<uintptr_t>(ps) - 1u);
        const uintptr_t page_end = (start + len + ps - 1u) & ~(static_cast<uintptr_t>(ps) - 1u);
        const size_t span = static_cast<size_t>(page_end - page_begin);
        const uintptr_t self_page =
            reinterpret_cast<uintptr_t>(&replace_code_words_self_anchor) & ~(static_cast<uintptr_t>(ps) - 1u);
        if (self_page >= page_begin && self_page < page_end) {
            return false;
        }
        const auto region = query_maps_prot(page_begin, span);
        const int restore_prot = region.non_writable_prot(PROT_READ | PROT_EXEC);

        if (mprotect(reinterpret_cast<void*>(page_begin), span, PROT_READ | PROT_WRITE) != 0) {
            __android_log_print(ANDROID_LOG_WARN, "ArkModLoader/HookBackend",
                                "patch_code_bytes: mprotect(RW) failed addr=%p errno=%d",
                                target, errno);
            return false;
        }
        if (out_written) *out_written = true;
        std::memcpy(target, bytes, len);
        __builtin___clear_cache(static_cast<char*>(target), static_cast<char*>(target) + len);
        const bool restored =
            (mprotect(reinterpret_cast<void*>(page_begin), span, restore_prot) == 0);
        if (!restored) {
            __android_log_print(ANDROID_LOG_WARN, "ArkModLoader/HookBackend",
                                "patch_code_bytes: mprotect(RX) failed addr=%p errno=%d",
                                target, errno);
        }
        __builtin___clear_cache(static_cast<char*>(target), static_cast<char*>(target) + len);
        return restored;
    }

    struct HookRecord {
        core::HookStrategy strategy = core::HookStrategy::VTableSlot;
        void** slot = nullptr;
        void* original = nullptr;
        void* inline_target = nullptr;
        void* trampoline = nullptr;
        core::StaticBridgeTable* bridge = nullptr;
        std::array<uint8_t, core::Arm64TrampolineBuilder::kPatchBytes> saved_bytes{};
    };

    const core::IBinaryImage* image_ = nullptr;
    std::shared_ptr<std::atomic<bool>> dynamic_inline_gate_;
    size_t page_size_ = static_cast<size_t>(sysconf(_SC_PAGESIZE) > 0 ? sysconf(_SC_PAGESIZE) : 4096);
    std::mutex mutex_;
    std::unordered_map<uint64_t, HookRecord> records_;
    std::vector<void*> trampoline_pages_;
    // Keep published slots alive for any stub that sampled the slot before unhook.
    std::vector<std::unique_ptr<std::atomic<void*>>> owned_bridge_slots_;
    uint64_t next_id_ = 1;
};

class AndroidLogger final : public core::ILogger {
public:
    void log(ArkLogLevel level, std::string_view tag, std::string_view message) override {
        int prio = ANDROID_LOG_INFO;
        switch (level) {
            case ARK_LOG_TRACE: prio = ANDROID_LOG_VERBOSE; break;
            case ARK_LOG_DEBUG: prio = ANDROID_LOG_DEBUG; break;
            case ARK_LOG_INFO:  prio = ANDROID_LOG_INFO; break;
            case ARK_LOG_WARN:  prio = ANDROID_LOG_WARN; break;
            case ARK_LOG_ERROR: prio = ANDROID_LOG_ERROR; break;
        }
        std::string full_tag = "ArkModLoader/";
        full_tag.append(tag);
        std::string msg(message);
        __android_log_write(prio, full_tag.c_str(), msg.c_str());
    }
};

class AndroidStorageProvider final : public core::IStorageProvider {
public:
    explicit AndroidStorageProvider(std::string base_dir) : base_dir_(std::move(base_dir)) {}

    std::string mods_root_dir() const override { return base_dir_ + "/mods"; }
    std::string cache_dir() const override { return base_dir_ + "/cache"; }
    std::string logs_dir() const override { return base_dir_ + "/logs"; }

    bool file_exists(std::string_view host_path) const override {
        std::string p(host_path);
        struct stat st{};
        // Check access(R_OK) first so nonexistent/unreadable paths fail in 1 FUSE IPC instead of 2;
        // Scoped Storage can expose metadata for files the app cannot open.
        return access(p.c_str(), R_OK) == 0 && stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }

private:
    std::string base_dir_;
};

class AndroidATraceSink final : public core::ITraceSink {
public:
    AndroidATraceSink() {
        void* handle = dlopen("libandroid.so", RTLD_NOW | RTLD_NOLOAD);
        if (!handle) {
            handle = dlopen("libandroid.so", RTLD_NOW);
        }
        if (!handle) return;
        is_enabled_fn_ = reinterpret_cast<IsEnabledFn>(dlsym(handle, "ATrace_isEnabled"));
        begin_fn_ = reinterpret_cast<BeginSectionFn>(dlsym(handle, "ATrace_beginSection"));
        end_fn_ = reinterpret_cast<EndSectionFn>(dlsym(handle, "ATrace_endSection"));
        available_ = (is_enabled_fn_ != nullptr && begin_fn_ != nullptr && end_fn_ != nullptr);
    }

    bool is_enabled() const noexcept override {
        return available_ && is_enabled_fn_();
    }

    void begin_section(const char* name) noexcept override {
        if (available_ && name) {
            begin_fn_(name);
        }
    }

    void end_section() noexcept override {
        if (available_) {
            end_fn_();
        }
    }

private:
    using IsEnabledFn = bool (*)();
    using BeginSectionFn = void (*)(const char*);
    using EndSectionFn = void (*)();

    IsEnabledFn is_enabled_fn_ = nullptr;
    BeginSectionFn begin_fn_ = nullptr;
    EndSectionFn end_fn_ = nullptr;
    bool available_ = false;
};

} // namespace

std::unique_ptr<core::IBinaryImage> create_elf_binary_image(std::string target_soname) {
    return std::make_unique<AndroidElfBinaryImage>(std::move(target_soname));
}

std::unique_ptr<core::IHookBackend> create_android_hook_backend(
    const core::IBinaryImage* image,
    std::shared_ptr<std::atomic<bool>> dynamic_inline_gate) {
    return std::make_unique<AndroidHookBackend>(image, std::move(dynamic_inline_gate));
}

std::unique_ptr<core::ILogger> create_android_logger() {
    return std::make_unique<AndroidLogger>();
}

std::unique_ptr<core::IStorageProvider> create_android_storage(std::string base_files_dir) {
    return std::make_unique<AndroidStorageProvider>(std::move(base_files_dir));
}

void install_android_atrace_sink() {
    static AndroidATraceSink s_sink;
    core::TraceMarker::set_sink(&s_sink);
}

} // namespace ark::android
