#include "g3d/archive.hpp"

#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <limits>
#include <regex>
#include <set>
#include <string_view>
#include <utility>

namespace g3d {
namespace {

constexpr std::uint64_t kHeaderSize = 64;
constexpr std::size_t kMaxEntries = 65536;
constexpr std::uint64_t kMaxNameLength = 1024;
constexpr std::uint64_t kMaxEntryLength = 0xFFFFFFFFull;
constexpr std::uint64_t kMaxHeaderAndTable = 8ull * 1024 * 1024;
constexpr std::uint32_t kNoMainXmlField = 0xFFFFFFFFu;
constexpr std::uint64_t kDigestLength = 32;

void add_error(std::vector<Diagnostic>& diagnostics, std::string message) {
    diagnostics.push_back({Diagnostic::Severity::error, 1, std::move(message)});
}

std::uint16_t get_u16(const std::vector<std::uint8_t>& data, std::uint64_t offset) {
    return static_cast<std::uint16_t>(data[offset] |
                                      (static_cast<std::uint16_t>(data[offset + 1]) << 8));
}

std::uint32_t get_u32(const std::vector<std::uint8_t>& data, std::uint64_t offset) {
    return static_cast<std::uint32_t>(data[offset]) |
           (static_cast<std::uint32_t>(data[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(data[offset + 2]) << 16) |
           (static_cast<std::uint32_t>(data[offset + 3]) << 24);
}

std::uint64_t get_u64(const std::vector<std::uint8_t>& data, std::uint64_t offset) {
    std::uint64_t value = 0;
    for (int i = 7; i >= 0; --i) value = (value << 8) | data[offset + static_cast<std::uint64_t>(i)];
    return value;
}

void put_u16(std::vector<std::uint8_t>& data, std::uint64_t offset, std::uint16_t value) {
    data[offset] = static_cast<std::uint8_t>(value & 0xFF);
    data[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
}

void put_u32(std::vector<std::uint8_t>& data, std::uint64_t offset, std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
        data[offset + static_cast<std::uint64_t>(i)] =
            static_cast<std::uint8_t>((value >> (i * 8)) & 0xFF);
}

void put_u64(std::vector<std::uint8_t>& data, std::uint64_t offset, std::uint64_t value) {
    for (int i = 0; i < 8; ++i)
        data[offset + static_cast<std::uint64_t>(i)] =
            static_cast<std::uint8_t>((value >> (i * 8)) & 0xFF);
}

bool add_u64(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
    if (a > std::numeric_limits<std::uint64_t>::max() - b) return false;
    out = a + b;
    return true;
}

bool round_up(std::uint64_t value, std::uint64_t alignment, std::uint64_t& out) {
    const std::uint64_t mask = alignment - 1;
    if (value > std::numeric_limits<std::uint64_t>::max() - mask) return false;
    out = (value + mask) & ~mask;
    return true;
}

bool is_power_of_two(std::uint64_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

std::uint32_t required_alignment(ArchiveKind kind) {
    switch (kind) {
    case ArchiveKind::xml: return 16;
    case ArchiveKind::ktx2: return 256;
    case ArchiveKind::bin: return 4096;
    case ArchiveKind::other: return 16;
    }
    return 0;
}

bool valid_kind(ArchiveKind kind) {
    return static_cast<unsigned>(kind) <= static_cast<unsigned>(ArchiveKind::other);
}

bool valid_utf8(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            if (c == 0) return false;
            ++i;
            continue;
        }
        std::size_t continuation = 0;
        std::uint32_t codepoint = 0;
        if ((c & 0xE0) == 0xC0) {
            if (c < 0xC2) return false;
            continuation = 1;
            codepoint = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            continuation = 2;
            codepoint = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            if (c > 0xF4) return false;
            continuation = 3;
            codepoint = c & 0x07;
        } else {
            return false;
        }
        if (i + continuation >= text.size()) return false;
        for (std::size_t j = 1; j <= continuation; ++j) {
            const auto next = static_cast<unsigned char>(text[i + j]);
            if ((next & 0xC0) != 0x80) return false;
            codepoint = (codepoint << 6) | (next & 0x3F);
        }
        if ((continuation == 2 && codepoint < 0x800) ||
            (continuation == 3 && codepoint < 0x10000) ||
            codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF))
            return false;
        i += continuation + 1;
    }
    return true;
}

int compare_names(std::string_view a, std::string_view b) {
    const auto common = std::min(a.size(), b.size());
    if (common != 0) {
        const int result = std::memcmp(a.data(), b.data(), common);
        if (result != 0) return result;
    }
    if (a.size() < b.size()) return -1;
    if (a.size() > b.size()) return 1;
    return 0;
}

const std::array<std::uint32_t, 256>& crc_table() {
    static const auto table = [] {
        std::array<std::uint32_t, 256> values{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t value = i;
            for (int bit = 0; bit < 8; ++bit)
                value = (value & 1) ? (0xEDB88320u ^ (value >> 1)) : (value >> 1);
            values[i] = value;
        }
        return values;
    }();
    return table;
}

std::uint32_t crc32(const std::uint8_t* data, std::size_t size) {
    std::uint32_t crc = 0xFFFFFFFFu;
    const auto& table = crc_table();
    for (std::size_t i = 0; i < size; ++i)
        crc = (crc >> 8) ^ table[(crc ^ data[i]) & 0xFF];
    return ~crc;
}

std::uint32_t rotate_right(std::uint32_t value, unsigned count) {
    return (value >> count) | (value << (32 - count));
}

std::array<std::uint8_t, kDigestLength> sha256(const std::uint8_t* data, std::size_t size) {
    static constexpr std::array<std::uint32_t, 64> constants = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };
    std::array<std::uint32_t, 8> state = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    auto process = [&](const std::uint8_t* block) {
        std::array<std::uint32_t, 64> words{};
        for (int i = 0; i < 16; ++i) {
            words[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                       (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                       (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                       static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const auto s0 = rotate_right(words[i - 15], 7) ^ rotate_right(words[i - 15], 18) ^
                            (words[i - 15] >> 3);
            const auto s1 = rotate_right(words[i - 2], 17) ^ rotate_right(words[i - 2], 19) ^
                            (words[i - 2] >> 10);
            words[i] = words[i - 16] + s0 + words[i - 7] + s1;
        }
        auto a = state[0], b = state[1], c = state[2], d = state[3];
        auto e = state[4], f = state[5], g = state[6], h = state[7];
        for (int i = 0; i < 64; ++i) {
            const auto s1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
            const auto ch = (e & f) ^ (~e & g);
            const auto temp1 = h + s1 + ch + constants[static_cast<std::size_t>(i)] + words[static_cast<std::size_t>(i)];
            const auto s0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
            const auto maj = (a & b) ^ (a & c) ^ (b & c);
            const auto temp2 = s0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
        state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    };
    std::size_t offset = 0;
    while (size - offset >= 64) {
        process(data + offset);
        offset += 64;
    }
    std::array<std::uint8_t, 128> tail{};
    const std::size_t remaining = size - offset;
    if (remaining != 0) std::memcpy(tail.data(), data + offset, remaining);
    tail[remaining] = 0x80;
    const std::size_t tail_blocks = remaining < 56 ? 1 : 2;
    const std::uint64_t bit_length = static_cast<std::uint64_t>(size) * 8;
    const std::size_t length_offset = tail_blocks * 64 - 8;
    for (int i = 0; i < 8; ++i)
        tail[length_offset + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>((bit_length >> ((7 - i) * 8)) & 0xFF);
    process(tail.data());
    if (tail_blocks == 2) process(tail.data() + 64);
    std::array<std::uint8_t, kDigestLength> digest{};
    for (std::size_t i = 0; i < state.size(); ++i) {
        digest[i * 4] = static_cast<std::uint8_t>((state[i] >> 24) & 0xFF);
        digest[i * 4 + 1] = static_cast<std::uint8_t>((state[i] >> 16) & 0xFF);
        digest[i * 4 + 2] = static_cast<std::uint8_t>((state[i] >> 8) & 0xFF);
        digest[i * 4 + 3] = static_cast<std::uint8_t>(state[i] & 0xFF);
    }
    return digest;
}

bool valid_name(const std::string& name, std::string& reason) {
    if (name.size() > kMaxNameLength) {
        reason = "name exceeds 1024 bytes";
        return false;
    }
    if (!valid_utf8(name)) {
        reason = "name is not valid UTF-8 or contains NUL";
        return false;
    }
    return safe_relative_path(name, reason);
}

} // namespace

bool PackedArchive::valid() const noexcept {
    return std::none_of(diagnostics.begin(), diagnostics.end(), [](const Diagnostic& d) {
        return d.severity == Diagnostic::Severity::error;
    });
}

bool Archive::valid() const noexcept {
    return std::none_of(diagnostics.begin(), diagnostics.end(), [](const Diagnostic& d) {
        return d.severity == Diagnostic::Severity::error;
    });
}

const ArchiveEntry* Archive::find(std::string_view name) const noexcept {
    const auto found = std::lower_bound(entries.begin(), entries.end(), name,
                                        [](const ArchiveEntry& entry, std::string_view value) {
                                            return compare_names(entry.name, value) < 0;
                                        });
    if (found == entries.end() || compare_names(found->name, name) != 0) return nullptr;
    return &*found;
}

PackedArchive pack_archive(const std::vector<ArchiveFile>& files, const std::string& main_xml,
                           bool include_digest) {
    PackedArchive out;
    out.has_digest = include_digest;
    if (files.size() > kMaxEntries) {
        add_error(out.diagnostics, "archive entry count exceeds 65536 (BINARY.md §9.7)");
        return out;
    }

    std::vector<ArchiveFile> sorted = files;
    for (const auto& file : sorted) {
        if (!valid_kind(file.kind))
            add_error(out.diagnostics, "<" + file.name + "> has an invalid archive entry kind");
        std::string reason;
        if (!valid_name(file.name, reason))
            add_error(out.diagnostics, "entry name '" + file.name + "' is invalid: " + reason +
                                           " (BINARY.md §9.6)");
        if (file.bytes.size() > kMaxEntryLength) {
            add_error(out.diagnostics, "entry '" + file.name +
                                           "' exceeds the 4 GiB - 1 entry limit (BINARY.md §9.7)");
        }
    }
    if (!out.valid()) return out;

    std::sort(sorted.begin(), sorted.end(), [](const ArchiveFile& a, const ArchiveFile& b) {
        return compare_names(a.name, b.name) < 0;
    });
    for (std::size_t i = 1; i < sorted.size(); ++i) {
        if (compare_names(sorted[i - 1].name, sorted[i].name) == 0) {
            add_error(out.diagnostics, "duplicate archive entry name: " + sorted[i].name);
            return out;
        }
    }

    std::size_t main_index = std::numeric_limits<std::size_t>::max();
    if (!main_xml.empty()) {
        const auto found = std::lower_bound(sorted.begin(), sorted.end(), main_xml,
                                            [](const ArchiveFile& entry, const std::string& value) {
                                                return compare_names(entry.name, value) < 0;
                                            });
        if (found == sorted.end() || found->name != main_xml) {
            add_error(out.diagnostics, "main XML entry '" + main_xml + "' is not in the archive");
            return out;
        }
        if (found->kind != ArchiveKind::xml) {
            add_error(out.diagnostics, "main XML entry '" + main_xml + "' must have kind xml");
            return out;
        }
        main_index = static_cast<std::size_t>(found - sorted.begin());
    }

    std::uint64_t names_length = 0;
    std::vector<std::uint32_t> name_offsets(sorted.size(), 0);
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        if (names_length > std::numeric_limits<std::uint32_t>::max() ||
            names_length + sorted[i].name.size() > std::numeric_limits<std::uint32_t>::max()) {
            add_error(out.diagnostics, "archive name blob exceeds the 32-bit nameOffset limit");
            return out;
        }
        name_offsets[i] = static_cast<std::uint32_t>(names_length);
        names_length += sorted[i].name.size();
    }
    std::uint64_t record_area = 0;
    if (!add_u64(static_cast<std::uint64_t>(sorted.size()) * 48, names_length, record_area)) {
        add_error(out.diagnostics, "archive entry table arithmetic overflows");
        return out;
    }
    if (record_area > kMaxHeaderAndTable - kHeaderSize) {
        add_error(out.diagnostics, "archive header plus table exceeds 8 MiB (BINARY.md §9.7)");
        return out;
    }

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(kHeaderSize), 0);
    std::uint64_t cursor = kHeaderSize;
    out.entries.reserve(sorted.size());
    for (const auto& file : sorted) {
        const std::uint64_t alignment = required_alignment(file.kind);
        std::uint64_t offset = 0;
        if (!round_up(cursor, alignment, offset)) {
            add_error(out.diagnostics, "archive layout arithmetic overflows 64-bit offsets");
            return out;
        }
        std::uint64_t end = 0;
        if (!add_u64(offset, file.bytes.size(), end)) {
            add_error(out.diagnostics, "archive layout arithmetic overflows 64-bit offsets");
            return out;
        }
        if (end > std::numeric_limits<std::size_t>::max()) {
            add_error(out.diagnostics, "archive layout exceeds the addressable size");
            return out;
        }
        bytes.resize(static_cast<std::size_t>(offset), 0);
        bytes.insert(bytes.end(), file.bytes.begin(), file.bytes.end());
        cursor = end;

        ArchiveEntryInfo info;
        info.name = file.name;
        info.kind = file.kind;
        info.file_offset = offset;
        info.stored_length = file.bytes.size();
        info.alignment = static_cast<std::uint32_t>(alignment);
        info.crc32 = file.bytes.empty() ? crc32(nullptr, 0) : crc32(file.bytes.data(), file.bytes.size());
        out.entries.push_back(std::move(info));
    }

    const std::uint64_t table_offset = cursor;
    std::uint64_t table_end = 0;
    if (!add_u64(table_offset, record_area, table_end)) {
        add_error(out.diagnostics, "archive entry table arithmetic overflows");
        return out;
    }
    if (table_end > std::numeric_limits<std::size_t>::max()) {
        add_error(out.diagnostics, "archive layout exceeds the addressable size");
        return out;
    }
    std::vector<std::uint8_t> table(static_cast<std::size_t>(record_area), 0);
    const std::uint64_t name_blob_offset = static_cast<std::uint64_t>(sorted.size()) * 48;
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        const auto& file = sorted[i];
        const auto& info = out.entries[i];
        const std::uint64_t record = static_cast<std::uint64_t>(i) * 48;
        put_u32(table, record, name_offsets[i]);
        put_u16(table, record + 4, static_cast<std::uint16_t>(file.name.size()));
        table[record + 6] = static_cast<std::uint8_t>(file.kind);
        table[record + 7] = 0;
        put_u64(table, record + 8, info.file_offset);
        put_u64(table, record + 16, info.stored_length);
        put_u64(table, record + 24, info.stored_length);
        put_u32(table, record + 32, info.alignment);
        put_u32(table, record + 36, info.crc32);
        put_u64(table, record + 40, 0);
        std::memcpy(table.data() + name_blob_offset + name_offsets[i], file.name.data(),
                    file.name.size());
    }
    bytes.insert(bytes.end(), table.begin(), table.end());

    const std::uint64_t digest_offset = table_end;
    std::uint64_t payload_end = table_end;
    if (include_digest && !add_u64(digest_offset, kDigestLength, payload_end)) {
        add_error(out.diagnostics, "archive layout arithmetic overflows");
        return out;
    }
    if (payload_end > std::numeric_limits<std::size_t>::max()) {
        add_error(out.diagnostics, "archive layout exceeds the addressable size");
        return out;
    }

    put_u32(bytes, 0, 0x41443347u);
    bytes[4] = 1;
    bytes[5] = static_cast<std::uint8_t>(kHeaderSize);
    put_u16(bytes, 6, include_digest ? 2u : 0u);
    put_u32(bytes, 8, static_cast<std::uint32_t>(sorted.size()));
    put_u32(bytes, 12, main_index == std::numeric_limits<std::size_t>::max()
                           ? kNoMainXmlField
                           : static_cast<std::uint32_t>(main_index));
    put_u32(bytes, 16, static_cast<std::uint32_t>(names_length));
    put_u32(bytes, 20, 0);
    put_u64(bytes, 24, table_offset);
    put_u64(bytes, 32, record_area);
    put_u64(bytes, 40, payload_end);
    bytes[48] = include_digest ? 1 : 0;
    bytes[49] = bytes[50] = bytes[51] = 0;
    put_u64(bytes, 52, include_digest ? digest_offset : 0);
    put_u32(bytes, 60, crc32(bytes.data(), 60));

    if (include_digest) {
        const auto digest = sha256(bytes.data(), static_cast<std::size_t>(digest_offset));
        bytes.insert(bytes.end(), digest.begin(), digest.end());
    }
    std::uint64_t padded_end = 0;
    if (!round_up(payload_end, 8, padded_end)) {
        add_error(out.diagnostics, "archive trailing padding arithmetic overflows");
        return out;
    }
    if (padded_end > std::numeric_limits<std::size_t>::max()) {
        add_error(out.diagnostics, "archive layout exceeds the addressable size");
        return out;
    }
    bytes.resize(static_cast<std::size_t>(padded_end), 0);

    out.bytes = std::move(bytes);
    out.main_xml_entry = main_index == std::numeric_limits<std::size_t>::max()
                             ? kNoMainXml
                             : main_index;
    return out;
}

Archive read_archive(const std::filesystem::path& path) {
    Archive out;
    out.source_path = path;

    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        add_error(out.diagnostics, "cannot open archive file: " + path.string());
        return out;
    }
    const std::streamoff raw_length = file.tellg();
    if (raw_length < 0) {
        add_error(out.diagnostics, "cannot determine archive file size: " + path.string());
        return out;
    }
    const auto length = static_cast<std::uint64_t>(raw_length);
    if (length < kHeaderSize) {
        add_error(out.diagnostics, "archive is " + std::to_string(length) +
                                       " bytes; minimum is 64 (BINARY.md §9.2)");
        return out;
    }
    if (length % 8 != 0) {
        add_error(out.diagnostics, "archive size " + std::to_string(length) +
                                       " is not a multiple of 8 (BINARY.md §9.4)");
        return out;
    }
    if (length > std::numeric_limits<std::size_t>::max()) {
        add_error(out.diagnostics, "archive exceeds this reader's address space");
        return out;
    }
    std::vector<std::uint8_t> data(static_cast<std::size_t>(length));
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(raw_length)) ||
        file.gcount() != raw_length) {
        add_error(out.diagnostics, "cannot read all " + std::to_string(length) +
                                       " bytes from archive file '" + path.string() + "'");
        return out;
    }

    if (std::memcmp(data.data(), "G3DA", 4) != 0) {
        add_error(out.diagnostics, "archive magic is not G3DA (BINARY.md §9.2)");
        return out;
    }
    const std::uint8_t format_version = data[4];
    if (format_version != 1) {
        add_error(out.diagnostics, "unsupported archive formatVersion " +
                                       std::to_string(format_version) + " (expected 1)");
        return out;
    }
    const std::uint64_t header_size = data[5];
    if (header_size < kHeaderSize) {
        add_error(out.diagnostics, "archive headerSize " + std::to_string(header_size) +
                                       " is smaller than 64 (BINARY.md §9.2)");
        return out;
    }
    if (header_size > data.size()) {
        add_error(out.diagnostics, "archive headerSize exceeds the file size");
        return out;
    }
    const std::uint16_t flags = get_u16(data, 6);
    if ((flags & 0xFFFDu) != 0) {
        add_error(out.diagnostics, "archive sets reserved or prohibited flags 0x" +
                                       std::to_string(flags) + " (BINARY.md §9.2)");
        return out;
    }
    if (get_u32(data, 20) != 0 || data[49] != 0 || data[50] != 0 || data[51] != 0) {
        add_error(out.diagnostics, "archive header reserved fields are non-zero (BINARY.md §9.2)");
        return out;
    }
    const std::uint32_t header_crc = get_u32(data, 60);
    if (crc32(data.data(), 60) != header_crc) {
        add_error(out.diagnostics, "archive headerCRC32 mismatch; not a G3D Archive (BINARY.md §9.2)");
        return out;
    }

    const std::uint32_t entry_count = get_u32(data, 8);
    if (entry_count > kMaxEntries) {
        add_error(out.diagnostics, "archive entry count " + std::to_string(entry_count) +
                                       " exceeds 65536 (BINARY.md §9.7)");
        return out;
    }
    const std::uint32_t main_xml = get_u32(data, 12);
    const std::uint32_t name_blob_length = get_u32(data, 16);
    const std::uint64_t table_offset = get_u64(data, 24);
    const std::uint64_t table_length = get_u64(data, 32);
    const std::uint64_t payload_end = get_u64(data, 40);
    const std::uint8_t digest_kind = data[48];
    const std::uint64_t digest_offset = get_u64(data, 52);
    if (digest_kind > 1) {
        add_error(out.diagnostics, "unknown contentDigestKind " + std::to_string(digest_kind));
        return out;
    }
    const bool digest_flag = (flags & 2u) != 0;
    if (digest_flag != (digest_kind != 0)) {
        add_error(out.diagnostics, "archive flags digest bit disagrees with contentDigestKind");
        return out;
    }
    if (digest_kind == 0 && digest_offset != 0) {
        add_error(out.diagnostics, "contentDigestOffset must be zero when no digest is present");
        return out;
    }
    if (header_size > kMaxHeaderAndTable || table_length > kMaxHeaderAndTable - header_size) {
        add_error(out.diagnostics, "archive header plus table exceeds 8 MiB (BINARY.md §9.7)");
        return out;
    }
    const std::uint64_t record_area = static_cast<std::uint64_t>(entry_count) * 48;
    if (record_area > table_length) {
        add_error(out.diagnostics, "archive entry records exceed entryTableLength");
        return out;
    }
    if (table_length - record_area != name_blob_length) {
        add_error(out.diagnostics, "archive nameBlobLength does not match the entry table");
        return out;
    }
    std::uint64_t table_end = 0;
    if (!add_u64(table_offset, table_length, table_end)) {
        add_error(out.diagnostics, "archive entry table offset arithmetic overflows");
        return out;
    }
    if (table_offset < header_size) {
        add_error(out.diagnostics, "archive entry table overlaps the header");
        return out;
    }
    if (table_end > payload_end) {
        add_error(out.diagnostics, "archive entry table extends past payloadEnd (BINARY.md §9.6)");
        return out;
    }
    if (payload_end > data.size()) {
        add_error(out.diagnostics, "archive payloadEnd exceeds the file size (BINARY.md §9.6)");
        return out;
    }
    if (digest_kind == 0) {
        if (payload_end != table_end) {
            add_error(out.diagnostics, "archive payloadEnd does not match the end of the entry table");
            return out;
        }
    } else {
        if (digest_offset != table_end ||
            digest_offset > std::numeric_limits<std::uint64_t>::max() - kDigestLength ||
            digest_offset + kDigestLength != payload_end) {
            add_error(out.diagnostics, "archive content digest is not placed after the entry table");
            return out;
        }
    }
    std::uint64_t padded_end = 0;
    if (!round_up(payload_end, 8, padded_end) || padded_end != data.size()) {
        add_error(out.diagnostics, "archive payloadEnd and trailing padding disagree with file size");
        return out;
    }

    if (main_xml != kNoMainXmlField && main_xml >= entry_count) {
        add_error(out.diagnostics, "archive mainXmlEntry is out of range");
        return out;
    }

    const std::uint64_t name_blob_start = table_offset + record_area;
    std::uint64_t expected_name_offset = 0;
    std::string previous_name;
    bool has_previous = false;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
    out.entries.reserve(entry_count);

    for (std::uint32_t i = 0; i < entry_count; ++i) {
        const std::uint64_t record = table_offset + static_cast<std::uint64_t>(i) * 48;
        const std::uint32_t name_offset = get_u32(data, record);
        const std::uint16_t name_length = get_u16(data, record + 4);
        const std::uint8_t kind_byte = data[record + 6];
        if (data[record + 7] != 0 || get_u64(data, record + 40) != 0) {
            add_error(out.diagnostics, "archive entry record reserved fields are non-zero");
            return out;
        }
        if (kind_byte > static_cast<std::uint8_t>(ArchiveKind::other)) {
            add_error(out.diagnostics, "archive entry has unknown kind " + std::to_string(kind_byte));
            return out;
        }
        const auto kind = static_cast<ArchiveKind>(kind_byte);
        if (name_length == 0) {
            add_error(out.diagnostics, "archive entry " + std::to_string(i) + " has an empty name");
            return out;
        }
        if (name_length > kMaxNameLength) {
            add_error(out.diagnostics, "archive entry name length " + std::to_string(name_length) +
                                           " exceeds 1024 bytes (BINARY.md §9.7)");
            return out;
        }
        if (static_cast<std::uint64_t>(name_offset) + name_length > name_blob_length ||
            name_offset != expected_name_offset) {
            add_error(out.diagnostics, "archive names are not packed in entry order");
            return out;
        }
        const std::string name(
            reinterpret_cast<const char*>(data.data() + name_blob_start + name_offset),
            name_length);
        std::string reason;
        if (!valid_name(name, reason)) {
            add_error(out.diagnostics, "archive entry '" + name + "' violates the path policy: " +
                                           reason + " (BINARY.md §9.6)");
            return out;
        }
        if (has_previous && compare_names(previous_name, name) >= 0) {
            add_error(out.diagnostics, "archive entry records are not sorted by unique name at '" +
                                           name + "' (BINARY.md §9.3)");
            return out;
        }
        previous_name = name;
        has_previous = true;
        expected_name_offset = static_cast<std::uint64_t>(name_offset) + name_length;

        const std::uint64_t file_offset = get_u64(data, record + 8);
        const std::uint64_t stored_length = get_u64(data, record + 16);
        const std::uint64_t original_length = get_u64(data, record + 24);
        const std::uint32_t alignment = get_u32(data, record + 32);
        const std::uint32_t stored_crc = get_u32(data, record + 36);
        if (original_length != stored_length) {
            add_error(out.diagnostics, "archive entry '" + name +
                                           "' storedLength and originalLength differ (" +
                                           "compression is prohibited, BINARY.md §9.2)");
            return out;
        }
        if (stored_length > kMaxEntryLength) {
            add_error(out.diagnostics, "archive entry '" + name +
                                           "' exceeds the 4 GiB - 1 entry limit (BINARY.md §9.7)");
            return out;
        }
        const std::uint32_t required = required_alignment(kind);
        if (!is_power_of_two(alignment) || alignment < required) {
            add_error(out.diagnostics, "archive entry '" + name + "' has invalid alignment " +
                                           std::to_string(alignment) + " (BINARY.md §9.4)");
            return out;
        }
        if (file_offset < header_size) {
            add_error(out.diagnostics, "archive entry '" + name + "' overlaps the header");
            return out;
        }
        if (file_offset % alignment != 0) {
            add_error(out.diagnostics, "archive entry '" + name +
                                           "' offset is not aligned to its declared alignment");
            return out;
        }
        std::uint64_t file_end = 0;
        if (!add_u64(file_offset, stored_length, file_end) || file_end > payload_end) {
            add_error(out.diagnostics, "archive entry '" + name +
                                           "' extends past payloadEnd (BINARY.md §9.6)");
            return out;
        }
        if (file_end > table_offset) {
            add_error(out.diagnostics, "archive entry '" + name +
                                           "' overlaps or follows the entry table");
            return out;
        }

        if (stored_length == 0) {
            const std::uint32_t actual_crc = crc32(nullptr, 0);
            if (stored_crc != actual_crc) {
                add_error(out.diagnostics, "archive entry '" + name + "' CRC32 mismatch");
                return out;
            }
        } else {
            const std::uint32_t actual_crc =
                crc32(data.data() + file_offset, static_cast<std::size_t>(stored_length));
            if (stored_crc != actual_crc) {
                add_error(out.diagnostics, "archive entry '" + name + "' CRC32 mismatch (BINARY.md §9.6)");
                return out;
            }
        }
        if (stored_length != 0)
            ranges.emplace_back(file_offset, file_end);

        ArchiveEntry entry;
        entry.name = name;
        entry.kind = kind;
        entry.bytes.assign(data.begin() + static_cast<std::size_t>(file_offset),
                           data.begin() + static_cast<std::size_t>(file_end));
        entry.file_offset = file_offset;
        entry.stored_length = stored_length;
        entry.alignment = alignment;
        entry.crc32 = stored_crc;
        out.entries.push_back(std::move(entry));
    }
    if (expected_name_offset != name_blob_length) {
        add_error(out.diagnostics, "archive name blob has unclaimed trailing bytes");
        return out;
    }
    if (main_xml != kNoMainXmlField && out.entries[main_xml].kind != ArchiveKind::xml) {
        add_error(out.diagnostics, "archive mainXmlEntry does not point to an xml entry");
        return out;
    }

    std::sort(ranges.begin(), ranges.end());
    for (std::size_t i = 1; i < ranges.size(); ++i) {
        if (ranges[i].first < ranges[i - 1].second) {
            add_error(out.diagnostics, "archive entries overlap (BINARY.md §9.6)");
            return out;
        }
    }

    if (digest_kind != 0) {
        const auto digest = sha256(data.data(), static_cast<std::size_t>(digest_offset));
        if (std::memcmp(digest.data(), data.data() + digest_offset, digest.size()) != 0) {
            add_error(out.diagnostics, "archive content SHA-256 digest mismatch (BINARY.md §9.6)");
            return out;
        }
    }

    ranges.emplace_back(0, header_size);
    if (table_length != 0) ranges.emplace_back(table_offset, table_end);
    if (digest_kind != 0) ranges.emplace_back(digest_offset, digest_offset + kDigestLength);
    std::sort(ranges.begin(), ranges.end());
    std::uint64_t cursor = 0;
    for (const auto& [begin, end] : ranges) {
        for (std::uint64_t gap = cursor; gap < begin; ++gap) {
            if (data[static_cast<std::size_t>(gap)] != 0) {
                add_error(out.diagnostics, "archive padding is not zero-filled at byte " +
                                               std::to_string(gap) + " (BINARY.md §9.4)");
                return out;
            }
        }
        if (end > cursor) cursor = end;
    }
    for (std::uint64_t gap = cursor; gap < data.size(); ++gap) {
        if (data[static_cast<std::size_t>(gap)] != 0) {
            add_error(out.diagnostics, "archive trailing padding is not zero-filled at byte " +
                                           std::to_string(gap) + " (BINARY.md §9.4)");
            return out;
        }
    }

    out.main_xml_entry = main_xml == kNoMainXmlField ? kNoMainXml : static_cast<std::size_t>(main_xml);
    out.has_digest = digest_kind != 0;
    return out;
}

Document load_archive(const std::filesystem::path& path) {
    const Archive archive = read_archive(path);
    Document doc;
    doc.source_path = path;
    if (!archive.valid()) {
        for (const auto& diagnostic : archive.diagnostics) {
            auto copy = diagnostic;
            copy.line = 1;
            doc.diagnostics.push_back(std::move(copy));
        }
        return doc;
    }
    if (archive.main_xml_entry == kNoMainXml) {
        report(doc, 1, "archive has no main XML entry (BINARY.md §9.2)");
        return doc;
    }
    const auto& main_bytes = archive.entries[archive.main_xml_entry].bytes;
    std::string xml;
    if (!main_bytes.empty())
        xml.assign(reinterpret_cast<const char*>(main_bytes.data()), main_bytes.size());
    auto first = parse(xml, path);
    if (!first.external_sections.empty()) {
        bool ok = true;
        for (const auto& section : first.external_sections) {
            if (section.name == "pool" || section.name == "license") continue;
            if (section.src.empty()) continue;
            std::string reason;
            if (!safe_relative_path(section.src, reason)) {
                report(first, section.line, "<" + section.name + "> src '" + section.src +
                                            "' violates the path policy: " + reason + " (FORMAT.md §5)");
                ok = false;
                continue;
            }
            const auto* entry = archive.find(section.src);
            if (!entry) {
                report(first, section.line, "cannot open external section '" + section.src + "'");
                ok = false;
                continue;
            }
            std::string text(reinterpret_cast<const char*>(entry->bytes.data()), entry->bytes.size());
            const auto decl = text.find("<?xml");
            if (decl == 0) {
                const auto end_decl = text.find("?>");
                if (end_decl != std::string::npos) text.erase(0, end_decl + 2);
            }
            if (text.find("src=") != std::string::npos) {
                report(first, section.line, "external section '" + section.src +
                                            "' must not itself use src (FORMAT.md §5)");
                ok = false;
                continue;
            }
            std::string pattern = "<" + section.name + "\\b[^>]*\\bsrc=\"" + section.src + "\"[^>]*/?>";
            std::regex re(pattern);
            xml = std::regex_replace(xml, re, text);
        }
        if (ok) {
            doc = parse(xml, path);
            if (!doc.valid()) return doc;
        } else {
            doc = std::move(first);
            return doc;
        }
    } else {
        doc = std::move(first);
        if (!doc.valid()) return doc;
    }

    if (!doc.pool.present) {
        report(doc, 1, "published archive must declare a <pool> (FORMAT.md §10, BINARY.md §7)");
    } else if (doc.pool.src != "pool.bin") {
        report(doc, doc.pool.line,
               "pool inside a .g3da must be named pool.bin (BINARY.md §8)");
    }
    for (const auto& asset : doc.assets) {
        if (!asset.relative_path)
            report(doc, asset.line, "published archive must not use relativePath=\"false\" (FORMAT.md §5)");
    }

    std::set<std::string> checked_names;
    auto require_entry = [&](const std::string& name, const std::string& owner) {
        if (name.empty() || !checked_names.insert(name).second) return;
        if (!archive.find(name))
            report(doc, 1, owner + " '" + name + "' has no archive entry (BINARY.md §9.6)");
    };
    for (const auto& asset : doc.assets) {
        if (asset.relative_path) require_entry(asset.file, "asset src");
    }
    for (const auto& external : doc.external_files) require_entry(external, "referenced file");

    auto check_ascii = [&](const Stream& stream, const std::string& owner) {
        if (stream.view.empty())
            report(doc, stream.line, "<" + stream.name + "> of " + owner +
                                         " uses an ASCII array; published archives must use the pool "
                                         "(FORMAT.md §10, BINARY.md §7)");
    };
    for (const auto& geometry : doc.geometries) {
        for (const auto& stream : geometry.streams)
            check_ascii(stream, "geometry '" + geometry.id + "'");
        for (const auto& stream : geometry.morph_streams)
            check_ascii(stream, "geometry '" + geometry.id + "'");
    }
    for (const auto& skeleton : doc.skeletons) {
        if (skeleton.has_inverse_bind)
            check_ascii(skeleton.inverse_bind, "skeleton '" + skeleton.id + "'");
    }
    for (const auto& animation : doc.animations) {
        for (const auto& sampler : animation.samplers) {
            if (sampler.has_input) check_ascii(sampler.input, "animation '" + animation.id + "'");
            if (sampler.has_output) check_ascii(sampler.output, "animation '" + animation.id + "'");
        }
    }

    if (doc.pool.present && doc.pool.src == "pool.bin") {
        if (const auto* entry = archive.find("pool.bin")) {
            if (entry->kind != ArchiveKind::bin)
                report(doc, doc.pool.line, "pool.bin must have archive kind bin (BINARY.md §9.3)");
            validate_pool_data(doc, entry->bytes);
        }
    }
    return doc;
}

} // namespace g3d
