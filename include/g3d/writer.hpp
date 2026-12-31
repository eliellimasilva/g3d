#pragma once
#include "g3d/model.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace g3d {

/// A small XML element tree used to build a G3D document. Attribute and text values
/// are escaped on serialization; callers are responsible for using the element and
/// attribute names of the §2–§15 grammars.
class XmlElement {
public:
    explicit XmlElement(std::string name);
    ~XmlElement();
    XmlElement(XmlElement&&) noexcept;
    XmlElement& operator=(XmlElement&&) noexcept;
    XmlElement(const XmlElement&) = delete;
    XmlElement& operator=(const XmlElement&) = delete;

    XmlElement& attr(std::string name, std::string value);
    XmlElement& attr(std::string name, long long value);
    XmlElement& attr(std::string name, int value);
    /// Throws std::invalid_argument for a non-finite value: G3D numbers must be finite.
    XmlElement& attr(std::string name, double value);

    XmlElement& child(std::string name);
    XmlElement& text(std::string content);

    [[nodiscard]] const std::string& name() const noexcept { return name_; }

private:
    friend std::string serialize_xml(const XmlElement& root, bool declaration);
    void write_to(std::string& out, int depth) const;
    std::string name_;
    std::vector<std::pair<std::string, std::string>> attrs_;
    std::vector<std::unique_ptr<XmlElement>> children_;
    std::string text_;
};

/// Serialize an element tree as UTF-8 XML with a two-space indent and an optional
/// XML declaration. The output ends with a newline.
[[nodiscard]] std::string serialize_xml(const XmlElement& root, bool declaration = true);

/// One bufferView to place. `byte_stride == 0` means tightly packed.
struct ViewSpec {
    std::string id;
    std::string target{"arrayBuffer"}; // arrayBuffer | elementArrayBuffer
    long long byte_stride{0};
    std::vector<std::uint8_t> bytes;
};

/// One buffer to place. `align` must be a power of two; the packer rounds it up to at
/// least 16 so every view can satisfy the absolute alignment rules of BINARY.md §4.
struct BufferSpec {
    std::string id;
    long long align{16};
    std::vector<ViewSpec> views;
};

/// Result of pack_pool(). When valid(), `bytes` is the complete zero-padded pool and
/// `buffers`/`views` are declarations ready to be emitted into a <mesh> section.
struct PackedPool {
    std::vector<std::uint8_t> bytes;
    std::vector<Buffer> buffers;
    std::vector<BufferView> views;
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool valid() const noexcept;
};

/// Lay out buffers and views into a deterministic pool: buffers in the supplied order
/// at their align boundaries, views in the supplied order at 4-byte boundaries (16 for
/// elementArrayBuffer), all gaps zero-filled. Invalid specs return diagnostics instead
/// of a pool.
[[nodiscard]] PackedPool pack_pool(const std::vector<BufferSpec>& buffers);

/// Append <pool> (with its <buffer> children) and the <bufferView> declarations to a
/// <mesh> element. Returns false when `src` is empty or the pool is invalid.
[[nodiscard]] bool append_pool(XmlElement& mesh, const PackedPool& pool, const std::string& src);

/// Serialize and write a document after parsing the serialized XML. Returns false and,
/// when `error` is non-null, explains the failure; no file is written on invalid XML.
[[nodiscard]] bool write_xml(const std::filesystem::path& path, const XmlElement& root,
                             std::string* error = nullptr);

/// Validate the serialized XML and the packed pool, check that the document's <pool>
/// declaration matches `pool_src` and the packed bytes, then write the document and the
/// pool file relative to the document's directory.
[[nodiscard]] bool write_document(const std::filesystem::path& path, const XmlElement& root,
                                  const PackedPool& pool, const std::string& pool_src,
                                  std::string* error = nullptr);

} // namespace g3d
