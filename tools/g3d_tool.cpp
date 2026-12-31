#include "g3d/archive.hpp"
#include "g3d/model.hpp"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

void usage() {
    std::cout << "G3D tools 0.1.0\n"
              << "Usage:\n"
              << "  g3d-tool validate <file.g3d>   Check the XML rules and, when declared, the pool\n"
              << "                                bytes (FORMAT.md §2–§17, BINARY.md §2–§7); KTX2\n"
              << "                                payloads are not read\n"
              << "  g3d-tool validate <file.g3da> Validate the archive and its embedded document\n"
              << "  g3d-tool inspect <file.g3d>   Print document summary\n"
              << "  g3d-tool inspect <file.g3da>  Print archive summary and entries\n"
              << "  g3d-tool pack <file.g3d> <out.g3da> [--digest]\n"
              << "                                Package the document and its relative references\n"
              << "  g3d-tool --help               Show this help\n";
}

void print_diagnostics(const std::string& path, const std::vector<g3d::Diagnostic>& diagnostics) {
    for (const auto& d : diagnostics) {
        const char* level = d.severity == g3d::Diagnostic::Severity::error ? "error" : "warning";
        std::cerr << path << ':' << d.line << ": " << level << ": " << d.message << '\n';
    }
}

const char* kind_name(g3d::ArchiveKind kind) {
    switch (kind) {
    case g3d::ArchiveKind::xml: return "xml";
    case g3d::ArchiveKind::ktx2: return "ktx2";
    case g3d::ArchiveKind::bin: return "bin";
    case g3d::ArchiveKind::other: return "other";
    }
    return "unknown";
}

g3d::ArchiveKind kind_for_path(const std::filesystem::path& path) {
    const auto extension = path.extension().string();
    if (extension == ".g3d") return g3d::ArchiveKind::xml;
    if (extension == ".ktx2") return g3d::ArchiveKind::ktx2;
    if (extension == ".bin") return g3d::ArchiveKind::bin;
    return g3d::ArchiveKind::other;
}

bool canonicalize_pool_src(std::string& xml, const std::string& canonical, std::string& error) {
    std::size_t search = 0;
    while (search < xml.size()) {
        const auto lt = xml.find('<', search);
        if (lt == std::string::npos) break;
        if (xml.compare(lt, 4, "<!--") == 0) {
            const auto end = xml.find("-->", lt + 4);
            if (end == std::string::npos) { error = "unterminated XML comment"; return false; }
            search = end + 3;
            continue;
        }
        if (xml.compare(lt, 2, "<?") == 0) {
            const auto end = xml.find("?>", lt + 2);
            if (end == std::string::npos) { error = "unterminated processing instruction"; return false; }
            search = end + 2;
            continue;
        }
        if (xml.compare(lt, 2, "<!") == 0) {
            const auto end = xml.find('>', lt + 2);
            if (end == std::string::npos) { error = "unterminated XML declaration"; return false; }
            search = end + 1;
            continue;
        }
        std::size_t end = lt + 1;
        char quote = 0;
        for (; end < xml.size(); ++end) {
            const char c = xml[end];
            if (quote != 0) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '>') {
                break;
            }
        }
        if (end == xml.size()) { error = "unterminated XML tag"; return false; }
        std::size_t pos = lt + 1;
        if (pos < end && xml[pos] == '/') { search = end + 1; continue; }
        const std::size_t name_start = pos;
        while (pos < end && !std::isspace(static_cast<unsigned char>(xml[pos])) && xml[pos] != '/') ++pos;
        const std::string_view name(xml.data() + name_start, pos - name_start);
        if (name != "pool") { search = end + 1; continue; }
        while (pos < end) {
            while (pos < end && std::isspace(static_cast<unsigned char>(xml[pos]))) ++pos;
            if (pos >= end || xml[pos] == '/') break;
            const std::size_t attr_start = pos;
            while (pos < end && !std::isspace(static_cast<unsigned char>(xml[pos])) &&
                   xml[pos] != '=' && xml[pos] != '/') ++pos;
            const std::string_view attr(xml.data() + attr_start, pos - attr_start);
            while (pos < end && std::isspace(static_cast<unsigned char>(xml[pos]))) ++pos;
            if (pos >= end || xml[pos] != '=') { error = "malformed <pool> start tag"; return false; }
            ++pos;
            while (pos < end && std::isspace(static_cast<unsigned char>(xml[pos]))) ++pos;
            if (pos >= end || (xml[pos] != '"' && xml[pos] != '\'')) {
                error = "malformed <pool> attribute value";
                return false;
            }
            const char value_quote = xml[pos++];
            const std::size_t value_start = pos;
            while (pos < end && xml[pos] != value_quote) ++pos;
            if (pos >= end) { error = "unterminated <pool> attribute value"; return false; }
            const std::size_t value_end = pos++;
            if (attr == "src") {
                xml.replace(value_start, value_end - value_start, canonical);
                return true;
            }
        }
        error = "<pool> has no src attribute";
        return false;
    }
    error = "document has no <pool> element";
    return false;
}

bool read_file(const std::filesystem::path& path, std::vector<std::uint8_t>& bytes, std::string& error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        error = "cannot open file '" + path.string() + "'";
        return false;
    }
    const auto size = file.tellg();
    if (size < 0) {
        error = "cannot determine file size: " + path.string();
        return false;
    }
    bytes.resize(static_cast<std::size_t>(size));
    file.seekg(0, std::ios::beg);
    if (size > 0 && (!file.read(reinterpret_cast<char*>(bytes.data()), size) || file.gcount() != size)) {
        error = "cannot read file '" + path.string() + "'";
        return false;
    }
    return true;
}

int pack_command(const std::filesystem::path& input, const std::filesystem::path& output, bool digest) {
    const auto doc = g3d::load(input);
    print_diagnostics(input.string(), doc.diagnostics);
    if (!doc.valid()) return 1;
    if (!doc.pool.present) {
        std::cerr << "error: a published archive requires a <pool> (FORMAT.md §10, BINARY.md §7)\n";
        return 1;
    }
    for (const auto& asset : doc.assets) {
        if (!asset.relative_path) {
            std::cerr << "error: a published archive must not use relativePath=\"false\" (FORMAT.md §5)\n";
            return 1;
        }
    }

    std::vector<g3d::ArchiveFile> files;
    std::string error;
    std::vector<std::uint8_t> main_bytes;
    if (!read_file(input, main_bytes, error)) {
        std::cerr << "error: " << error << '\n';
        return 1;
    }
    if (doc.pool.src != "pool.bin") {
        std::string xml(reinterpret_cast<const char*>(main_bytes.data()), main_bytes.size());
        if (!canonicalize_pool_src(xml, "pool.bin", error)) {
            std::cerr << "error: cannot canonicalize pool/@src: " << error << '\n';
            return 1;
        }
        main_bytes.assign(xml.begin(), xml.end());
    }
    const std::string main_name = input.filename().string();
    files.push_back({main_name, g3d::ArchiveKind::xml, std::move(main_bytes)});

    std::map<std::string, std::string> referenced;
    for (const auto& external : doc.external_files) {
        if (external.empty()) continue;
        referenced[external] = doc.pool.present && external == doc.pool.src ? "pool.bin" : external;
    }
    for (const auto& asset : doc.assets)
        if (!asset.file.empty()) referenced.emplace(asset.file, asset.file);
    for (const auto& [source_name, archive_name] : referenced) {
        std::vector<std::uint8_t> bytes;
        if (!read_file(input.parent_path() / source_name, bytes, error)) {
            std::cerr << "error: referenced file '" << source_name << "': " << error << '\n';
            return 1;
        }
        files.push_back({archive_name, kind_for_path(archive_name), std::move(bytes)});
    }

    const auto packed = g3d::pack_archive(files, main_name, digest);
    print_diagnostics(output.string(), packed.diagnostics);
    if (!packed.valid()) return 1;

    std::error_code ec;
    if (!output.parent_path().empty()) std::filesystem::create_directories(output.parent_path(), ec);
    std::ofstream out(output, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::cerr << "error: cannot open '" << output.string() << "' for writing\n";
        return 1;
    }
    out.write(reinterpret_cast<const char*>(packed.bytes.data()),
              static_cast<std::streamsize>(packed.bytes.size()));
    if (!out) {
        std::cerr << "error: cannot write '" << output.string() << "'\n";
        return 1;
    }
    out.close();

    const auto check = g3d::load_archive(output);
    if (!check.valid()) {
        print_diagnostics(output.string(), check.diagnostics);
        std::filesystem::remove(output, ec);
        return 1;
    }
    std::cout << "Wrote G3D Archive: " << output.string() << " (" << packed.entries.size() << " entries)\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h")) {
        usage();
        return 0;
    }
    if (argc < 2) { usage(); return 2; }

    const std::string command = argv[1];
    if (command == "pack") {
        if (argc < 4 || argc > 5 || (argc == 5 && std::string(argv[4]) != "--digest")) {
            usage();
            return 2;
        }
        return pack_command(argv[2], argv[3], argc == 5);
    }
    if (command != "validate" && command != "inspect") {
        std::cerr << "error: unknown command: " << command << "\n";
        usage();
        return 2;
    }
    if (argc != 3) { usage(); return 2; }

    const std::string path = argv[2];
    const bool archive_path = std::filesystem::path(path).extension() == ".g3da";

    if (command == "validate" && archive_path) {
        const auto doc = g3d::load_archive(path);
        print_diagnostics(path, doc.diagnostics);
        if (!doc.valid()) return 1;
        std::cout << "Valid G3D Archive: " << path << '\n';
        return 0;
    }
    if (command == "inspect" && archive_path) {
        const auto archive = g3d::read_archive(path);
        print_diagnostics(path, archive.diagnostics);
        if (!archive.valid()) return 1;
        std::cout << "G3D Archive: " << path << '\n'
                  << "Entries: " << archive.entries.size() << '\n'
                  << "Digest: " << (archive.has_digest ? "sha256" : "none") << '\n';
        if (archive.main_xml_entry != g3d::kNoMainXml)
            std::cout << "Main XML: " << archive.entries[archive.main_xml_entry].name << '\n';
        else
            std::cout << "Main XML: (none)\n";
        for (const auto& entry : archive.entries) {
            std::cout << "  " << kind_name(entry.kind) << " offset=" << entry.file_offset
                      << " bytes=" << entry.stored_length << " align=" << entry.alignment
                      << " crc32=0x";
            const auto flags = std::cout.flags();
            const auto fill = std::cout.fill();
            std::cout.width(8);
            std::cout.fill('0');
            std::cout << std::hex << entry.crc32 << std::dec;
            std::cout.flags(flags);
            std::cout.fill(fill);
            std::cout << ' ' << entry.name << '\n';
        }
        return 0;
    }

    const auto doc = g3d::load(path);
    print_diagnostics(path, doc.diagnostics);

    if (command == "inspect") {
        std::cout << "G3D document: " << doc.source_path.string() << '\n'
                  << "Version: " << (doc.version.empty() ? "(unspecified)" : doc.version) << '\n'
                  << "Assets: " << doc.assets.size() << '\n'
                  << "External sidecars: " << doc.external_files.size() << '\n';
        for (const auto& asset : doc.assets)
            std::cout << "  asset id=" << asset.id << " type=" << asset.type
                      << (asset.file.empty() ? "" : " file=" + asset.file) << '\n';
    }

    if (!doc.valid()) return 1;
    if (command == "validate") std::cout << "Valid G3D document: " << path << '\n';
    return 0;
}
