#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ark::runtime {

struct ZipExtractOptions {
    uint32_t max_entries = 4096u;
    uint64_t max_entry_bytes = 512ull * 1024ull * 1024ull;  /* 512 MiB per entry (blocks deflate bombs) */
    uint64_t max_total_bytes = 2048ull * 1024ull * 1024ull; /* 2 GiB aggregate per archive */
    bool verify_crc32 = true;
    bool verify_uncompressed_size = true;
    bool allow_native_shared_libs = false; /* ONLY enabled inside signed .amod staging verification */
};

struct ZipArchiveResult {
    bool ok = false;
    uint32_t file_count = 0;
    uint64_t total_bytes = 0;
    std::string error;
};

/**
 * Hardened streaming ZIP archive extractor.
 *
 * Security & integrity guarantees:
 *  - Parses Central Directory (not Local File Headers alone) and rejects traversal, symlinks,
 *    duplicate entries, executable extensions, and ELF/DEX magic headers.
 *  - Verifies streaming IEEE CRC-32 and uncompressed byte counts on both STORED and DEFLATE entries.
 *  - Enforces per-entry and aggregate byte ceilings during streaming decompression to stop ZIP bombs.
 *  - Backed unconditionally by vendored miniz 3.1.2 for audited ZIP parsing & RFC 1951 DEFLATE
 *    across Android, iOS, Windows, Linux, and macOS.
 */
class SecureZipExtractor {
public:
    [[nodiscard]] static bool has_zlib_deflate() noexcept;
    [[nodiscard]] static bool is_safe_relative_entry_path(std::string_view rel_path) noexcept;
    [[nodiscard]] static bool is_blocked_executable_filename(std::string_view name) noexcept;
    [[nodiscard]] static bool is_native_shared_lib_filename(std::string_view name) noexcept;
    [[nodiscard]] static bool has_blocked_binary_magic(const uint8_t* data, size_t len) noexcept;

    [[nodiscard]] static ZipArchiveResult extract(const std::string& zip_path,
                                                  const std::string& dest_dir,
                                                  const ZipExtractOptions& opts = {});

    /* Read small bounded text/JSON entries matching prefix+suffix directly into memory (e.g. APK assets/ark_profiles). */
    [[nodiscard]] static std::vector<std::pair<std::string, std::string>> read_matching_entries(
        const std::string& zip_path,
        std::string_view prefix,
        std::string_view suffix,
        size_t max_entry_bytes = 4u * 1024u * 1024u,
        size_t max_entries = 64u);
};

struct ZipWriteEntry {
    std::string archive_path;
    std::filesystem::path source_file;
    std::string inline_bytes;
    bool is_inline = false;
};

struct ZipCollectResult {
    bool ok = true;
    uint32_t collected_files = 0;
    uint32_t excluded_entries = 0;
    uint32_t empty_directories = 0;
    std::vector<std::string> errors;
};

/**
 * Pure-C++ streaming ZIP archive writer backed by vendored miniz 3.1.2 (MINIZ_NO_STDIO safe).
 * Writes atomically via a sibling temporary file and atomic rename.
 */
class SecureZipWriter {
public:
    [[nodiscard]] static ZipArchiveResult create_from_entries(
        const std::string& zip_path,
        const std::vector<ZipWriteEntry>& entries);

    [[nodiscard]] static ZipCollectResult collect_directory_entries_checked(
        const std::filesystem::path& root_dir,
        std::string_view archive_prefix,
        std::vector<ZipWriteEntry>& out_entries,
        const std::function<bool(std::string_view rel_posix)>& include_filter = {});

    static void collect_directory_entries(
        const std::filesystem::path& root_dir,
        std::string_view archive_prefix,
        std::vector<ZipWriteEntry>& out_entries,
        const std::function<bool(std::string_view rel_posix)>& include_filter = {});
};

} // namespace ark::runtime
