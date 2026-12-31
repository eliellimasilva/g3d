#pragma once
#include "g3d/model.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace g3d {

inline constexpr std::size_t kNoMainXml = static_cast<std::size_t>(-1);

enum class ArchiveKind : std::uint8_t {
    xml = 0,
    ktx2 = 1,
    bin = 2,
    other = 3,
};

struct ArchiveFile {
    std::string name;
    ArchiveKind kind{ArchiveKind::other};
    std::vector<std::uint8_t> bytes;
};

struct ArchiveEntryInfo {
    std::string name;
    ArchiveKind kind{ArchiveKind::other};
    std::uint64_t file_offset{0};
    std::uint64_t stored_length{0};
    std::uint32_t alignment{0};
    std::uint32_t crc32{0};
};

struct PackedArchive {
    std::vector<std::uint8_t> bytes;
    std::vector<ArchiveEntryInfo> entries;
    std::size_t main_xml_entry{kNoMainXml};
    bool has_digest{false};
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool valid() const noexcept;
};

struct ArchiveEntry {
    std::string name;
    ArchiveKind kind{ArchiveKind::other};
    std::vector<std::uint8_t> bytes;
    std::uint64_t file_offset{0};
    std::uint64_t stored_length{0};
    std::uint32_t alignment{0};
    std::uint32_t crc32{0};
};

struct Archive {
    std::filesystem::path source_path;
    std::vector<ArchiveEntry> entries;
    std::size_t main_xml_entry{kNoMainXml};
    bool has_digest{false};
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] const ArchiveEntry* find(std::string_view name) const noexcept;
};

/// Build a deterministic G3D Archive (.g3da) from files. Entries are sorted by name;
/// `main_xml` names the document entry or is empty for no main document.
[[nodiscard]] PackedArchive pack_archive(const std::vector<ArchiveFile>& files,
                                         const std::string& main_xml = {},
                                         bool include_digest = false);

/// Read and validate a .g3da container without parsing its document.
[[nodiscard]] Archive read_archive(const std::filesystem::path& path);

/// Read a .g3da, parse its main document, resolve archive references, and validate the
/// embedded pool bytes.
[[nodiscard]] Document load_archive(const std::filesystem::path& path);

} // namespace g3d
