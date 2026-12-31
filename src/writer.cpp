#include "g3d/writer.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace g3d {
namespace {

bool valid_id(std::string_view id) {
    auto alpha = [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    };
    auto digit = [](unsigned char c) { return c >= '0' && c <= '9'; };
    if (id.empty()) return false;
    auto first = static_cast<unsigned char>(id.front());
    if (!(alpha(first) || first == '_')) return false;
    for (char c : id.substr(1)) {
        auto u = static_cast<unsigned char>(c);
        if (!(alpha(u) || digit(u) || c == '_' || c == '.' || c == '-')) return false;
    }
    return true;
}

bool is_power_of_two(long long value) {
    return value > 0 && (value & (value - 1)) == 0;
}

bool round_up(uint64_t value, uint64_t alignment, uint64_t& out) {
    const uint64_t mask = alignment - 1;
    if (value > std::numeric_limits<uint64_t>::max() - mask) return false;
    out = (value + mask) & ~mask;
    return true;
}

std::string format_number(double value) {
    if (!std::isfinite(value))
        throw std::invalid_argument("G3D XML numbers must be finite");
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (result.ec == std::errc{}) return std::string(buffer, result.ptr);
    throw std::invalid_argument("G3D XML number cannot be formatted");
}

std::string escape_attr(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (char c : value) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out += c; break;
        }
    }
    return out;
}

std::string escape_text(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (char c : value) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        default: out += c; break;
        }
    }
    return out;
}

void add_error(PackedPool& pool, std::string message) {
    pool.diagnostics.push_back({Diagnostic::Severity::error, 1, std::move(message)});
}

bool write_file(const std::filesystem::path& path, std::string_view data, std::string* error) {
    std::error_code ec;
    const auto parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            if (error) *error = "cannot create directory '" + parent.string() + "': " + ec.message();
            return false;
        }
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot open '" + path.string() + "' for writing";
        return false;
    }
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!out) {
        if (error) *error = "cannot write '" + path.string() + "'";
        return false;
    }
    return true;
}

bool write_file(const std::filesystem::path& path, const std::vector<std::uint8_t>& data,
                std::string* error) {
    if (data.empty()) return write_file(path, std::string_view{}, error);
    return write_file(path, std::string_view(reinterpret_cast<const char*>(data.data()), data.size()), error);
}

bool same_declarations(const Document& doc, const PackedPool& pool) {
    if (doc.buffers.size() != pool.buffers.size() || doc.views.size() != pool.views.size()) return false;
    for (std::size_t i = 0; i < pool.buffers.size(); ++i) {
        const auto& a = doc.buffers[i];
        const auto& b = pool.buffers[i];
        if (a.id != b.id || a.byte_offset != b.byte_offset || a.byte_length != b.byte_length ||
            a.align != b.align)
            return false;
    }
    for (std::size_t i = 0; i < pool.views.size(); ++i) {
        const auto& a = doc.views[i];
        const auto& b = pool.views[i];
        if (a.id != b.id || a.buffer != b.buffer || a.byte_offset != b.byte_offset ||
            a.byte_length != b.byte_length || a.byte_stride != b.byte_stride || a.target != b.target)
            return false;
    }
    return true;
}

} // namespace

XmlElement::XmlElement(std::string name) : name_(std::move(name)) {}
XmlElement::~XmlElement() = default;
XmlElement::XmlElement(XmlElement&&) noexcept = default;
XmlElement& XmlElement::operator=(XmlElement&&) noexcept = default;

void XmlElement::write_to(std::string& out, int depth) const {
    out.append(static_cast<std::size_t>(depth) * 2, ' ');
    out += '<';
    out += name_;
    for (const auto& [name, value] : attrs_) {
        out += ' ';
        out += name;
        out += "=\"";
        out += escape_attr(value);
        out += '"';
    }
    const bool has_children = !children_.empty();
    const bool has_text = !text_.empty();
    if (!has_children && !has_text) {
        out += "/>";
        return;
    }
    out += '>';
    if (!has_children) {
        out += escape_text(text_);
        out += "</";
        out += name_;
        out += '>';
        return;
    }
    out += '\n';
    for (const auto& child : children_) {
        child->write_to(out, depth + 1);
        out += '\n';
    }
    out.append(static_cast<std::size_t>(depth) * 2, ' ');
    out += "</";
    out += name_;
    out += '>';
}

XmlElement& XmlElement::attr(std::string name, std::string value) {
    for (auto& [key, current] : attrs_) {
        if (key == name) {
            current = std::move(value);
            return *this;
        }
    }
    attrs_.emplace_back(std::move(name), std::move(value));
    return *this;
}

XmlElement& XmlElement::attr(std::string name, long long value) {
    return attr(std::move(name), std::to_string(value));
}

XmlElement& XmlElement::attr(std::string name, int value) {
    return attr(std::move(name), static_cast<long long>(value));
}

XmlElement& XmlElement::attr(std::string name, double value) {
    return attr(std::move(name), format_number(value));
}

XmlElement& XmlElement::child(std::string name) {
    children_.push_back(std::make_unique<XmlElement>(std::move(name)));
    return *children_.back();
}

XmlElement& XmlElement::text(std::string content) {
    text_ = std::move(content);
    return *this;
}

std::string serialize_xml(const XmlElement& root, bool declaration) {
    std::string out;
    if (declaration) out += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    root.write_to(out, 0);
    out += '\n';
    return out;
}

bool PackedPool::valid() const noexcept {
    return std::none_of(diagnostics.begin(), diagnostics.end(), [](const Diagnostic& d) {
        return d.severity == Diagnostic::Severity::error;
    });
}

PackedPool pack_pool(const std::vector<BufferSpec>& buffers) {
    PackedPool out;
    if (buffers.empty()) {
        add_error(out, "<pool> requires at least one buffer");
        return out;
    }

    std::set<std::string> buffer_ids;
    std::set<std::string> view_ids;
    for (const auto& buffer : buffers) {
        if (!valid_id(buffer.id))
            add_error(out, "<buffer> id is invalid: '" + buffer.id + "'");
        else if (!buffer_ids.insert(buffer.id).second)
            add_error(out, "duplicate buffer id: " + buffer.id);
        if (!is_power_of_two(buffer.align))
            add_error(out, "<buffer id=\"" + buffer.id + "\"> align must be a positive power of two");
        if (buffer.views.empty())
            add_error(out, "<buffer id=\"" + buffer.id + "\"> declares no views");
        for (const auto& view : buffer.views) {
            if (!valid_id(view.id))
                add_error(out, "<bufferView> id is invalid: '" + view.id + "'");
            else if (!view_ids.insert(view.id).second)
                add_error(out, "duplicate bufferView id: " + view.id);
            if (view.target != "arrayBuffer" && view.target != "elementArrayBuffer")
                add_error(out, "<bufferView id=\"" + view.id + "\"> target must be arrayBuffer or "
                               "elementArrayBuffer");
            if (view.bytes.empty())
                add_error(out, "<bufferView id=\"" + view.id + "\"> requires at least one byte");
            if (view.byte_stride < 0)
                add_error(out, "<bufferView id=\"" + view.id + "\"> byteStride must not be negative");
            else if (view.byte_stride > 0 && view.byte_stride % 4 != 0)
                add_error(out, "<bufferView id=\"" + view.id + "\"> byteStride must be a multiple of 4");
            else if (view.byte_stride > 0 &&
                     static_cast<uint64_t>(view.byte_stride) > view.bytes.size())
                add_error(out, "<bufferView id=\"" + view.id + "\"> byteStride exceeds byteLength");
            if (view.bytes.size() > static_cast<std::size_t>(std::numeric_limits<long long>::max()))
                add_error(out, "<bufferView id=\"" + view.id + "\"> is too large");
        }
    }
    if (!out.valid()) return out;

    uint64_t cursor = 0;
    for (const auto& buffer : buffers) {
        const uint64_t align = static_cast<uint64_t>(std::max(buffer.align, 16LL));
        uint64_t buffer_offset = 0;
        if (!round_up(cursor, align, buffer_offset)) {
            add_error(out, "pool layout overflows 64-bit arithmetic");
            return out;
        }
        if (buffer_offset > static_cast<uint64_t>(std::numeric_limits<long long>::max()) ||
            buffer_offset > static_cast<uint64_t>(std::numeric_limits<std::size_t>::max())) {
            add_error(out, "pool layout exceeds the addressable size");
            return out;
        }
        out.bytes.resize(static_cast<std::size_t>(buffer_offset), 0);

        uint64_t view_cursor = 0;
        for (const auto& view : buffer.views) {
            const uint64_t view_align = view.target == "elementArrayBuffer" ? 16 : 4;
            uint64_t relative = 0;
            if (!round_up(view_cursor, view_align, relative)) {
                add_error(out, "pool layout overflows 64-bit arithmetic");
                return out;
            }
            if (buffer_offset > std::numeric_limits<uint64_t>::max() - relative) {
                add_error(out, "pool layout overflows 64-bit arithmetic");
                return out;
            }
            const uint64_t absolute = buffer_offset + relative;
            if (absolute > static_cast<uint64_t>(std::numeric_limits<long long>::max()) ||
                absolute > static_cast<uint64_t>(std::numeric_limits<std::size_t>::max())) {
                add_error(out, "pool layout exceeds the addressable size");
                return out;
            }
            out.bytes.resize(static_cast<std::size_t>(absolute), 0);
            out.bytes.insert(out.bytes.end(), view.bytes.begin(), view.bytes.end());
            if (relative > std::numeric_limits<uint64_t>::max() - view.bytes.size()) {
                add_error(out, "pool layout overflows 64-bit arithmetic");
                return out;
            }
            view_cursor = relative + view.bytes.size();

            BufferView declaration;
            declaration.id = view.id;
            declaration.buffer = buffer.id;
            declaration.byte_offset = static_cast<long long>(relative);
            declaration.byte_length = static_cast<long long>(view.bytes.size());
            declaration.byte_stride = view.byte_stride;
            declaration.target = view.target;
            declaration.line = 1;
            out.views.push_back(std::move(declaration));
        }

        if (buffer_offset > std::numeric_limits<uint64_t>::max() - view_cursor) {
            add_error(out, "pool layout overflows 64-bit arithmetic");
            return out;
        }
        cursor = buffer_offset + view_cursor;

        Buffer declaration;
        declaration.id = buffer.id;
        declaration.byte_offset = static_cast<long long>(buffer_offset);
        declaration.byte_length = static_cast<long long>(view_cursor);
        declaration.align = static_cast<long long>(align);
        declaration.line = 1;
        out.buffers.push_back(std::move(declaration));
    }
    return out;
}

bool append_pool(XmlElement& mesh, const PackedPool& pool, const std::string& src) {
    if (!pool.valid() || pool.bytes.empty() || src.empty()) return false;
    auto& declaration = mesh.child("pool");
    declaration.attr("src", src);
    declaration.attr("byteLength", static_cast<long long>(pool.bytes.size()));
    for (const auto& buffer : pool.buffers) {
        auto& element = declaration.child("buffer");
        element.attr("id", buffer.id);
        element.attr("byteOffset", buffer.byte_offset);
        element.attr("byteLength", buffer.byte_length);
        element.attr("align", buffer.align);
    }
    for (const auto& view : pool.views) {
        auto& element = mesh.child("bufferView");
        element.attr("id", view.id);
        element.attr("buffer", view.buffer);
        element.attr("byteOffset", view.byte_offset);
        element.attr("byteLength", view.byte_length);
        element.attr("byteStride", view.byte_stride);
        element.attr("target", view.target);
    }
    return true;
}

bool write_xml(const std::filesystem::path& path, const XmlElement& root, std::string* error) {
    const std::string xml = serialize_xml(root);
    const Document parsed = parse(xml);
    if (!parsed.valid()) {
        if (error) {
            for (const auto& diagnostic : parsed.diagnostics) {
                if (diagnostic.severity != Diagnostic::Severity::error) continue;
                *error = diagnostic.message;
                break;
            }
        }
        return false;
    }
    if (parsed.pool.present) {
        if (error) *error = "write_xml does not write pool bytes; use write_document";
        return false;
    }
    return write_file(path, xml, error);
}

bool write_document(const std::filesystem::path& path, const XmlElement& root,
                    const PackedPool& pool, const std::string& pool_src, std::string* error) {
    if (!pool.valid()) {
        if (error) {
            for (const auto& diagnostic : pool.diagnostics) {
                if (diagnostic.severity != Diagnostic::Severity::error) continue;
                *error = diagnostic.message;
                break;
            }
        }
        return false;
    }
    if (pool.bytes.empty() || pool_src.empty()) {
        if (error) *error = "write_document requires pool bytes and a pool src";
        return false;
    }

    const std::string xml = serialize_xml(root);
    const Document parsed = parse(xml);
    if (!parsed.valid()) {
        if (error) {
            for (const auto& diagnostic : parsed.diagnostics) {
                if (diagnostic.severity != Diagnostic::Severity::error) continue;
                *error = diagnostic.message;
                break;
            }
        }
        return false;
    }
    if (!parsed.pool.present) {
        if (error) *error = "write_document requires a <pool> declaration in the document";
        return false;
    }
    if (parsed.pool.src != pool_src) {
        if (error) *error = "pool src in the document does not match the supplied pool path";
        return false;
    }
    if (parsed.pool.byte_length != static_cast<long long>(pool.bytes.size())) {
        if (error) *error = "pool byteLength in the document does not match the packed bytes";
        return false;
    }
    if (!same_declarations(parsed, pool)) {
        if (error) *error = "buffer/bufferView declarations in the document do not match the packed pool";
        return false;
    }

    const auto pool_path = path.parent_path() / std::filesystem::path(pool_src);
    if (!write_file(pool_path, pool.bytes, error)) return false;
    return write_file(path, xml, error);
}

} // namespace g3d
