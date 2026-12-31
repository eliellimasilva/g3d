#include "g3d/model.hpp"

#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <cstring>
#include <iostream>
#include <iterator>
#include <regex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace g3d {
namespace {

constexpr std::size_t kMaxDocumentBytes = 8ull * 1024 * 1024;
constexpr std::size_t kMaxDepth = 64;

struct Tag {
    std::string name;
    std::unordered_map<std::string, std::string> attrs;
    bool closing{false};
    bool self_closing{false};
    std::size_t line{1};
};

struct Frame {
    std::string name;
    std::size_t line{1};
    std::size_t node_index{SIZE_MAX}; // only set for a <node> frame
    long long text_numbers{0};        // values seen in this element's text, for streams
    bool foreign{false};              // inside an allowed extension subtree
    bool unknown{false};              // unknown element: skip its subtree
    bool external_src{false};         // top-level section declared via src (must stay empty)
    bool external_reported{false};    // reported that an external section has children
    std::vector<std::string> namespaces; // xmlns prefixes declared on this element
};

struct Reference {
    std::string id;
    std::string kind;
    std::size_t line{1};
};

bool name_char(char c) {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) || c == '_' || c == '-' || c == ':' || c == '.';
}

bool parse_tag(std::string_view raw, std::size_t line, Tag& out, std::string& error) {
    out.line = line;
    std::size_t i = 0;
    while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
    if (i < raw.size() && raw[i] == '/') { out.closing = true; ++i; }
    while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
    const auto begin = i;
    while (i < raw.size() && name_char(raw[i])) ++i;
    if (begin == i) { error = "tag name is missing"; return false; }
    out.name = std::string(raw.substr(begin, i - begin));
    if (out.closing) {
        while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
        if (i != raw.size()) { error = "unexpected content in closing tag"; return false; }
        return true;
    }

    while (i < raw.size()) {
        while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
        if (i == raw.size()) break;
        if (raw[i] == '/') {
            ++i;
            while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
            if (i != raw.size()) { error = "unexpected content after '/'"; return false; }
            out.self_closing = true;
            break;
        }
        const auto key_begin = i;
        while (i < raw.size() && name_char(raw[i])) ++i;
        if (key_begin == i) { error = "invalid attribute name"; return false; }
        std::string key(raw.substr(key_begin, i - key_begin));
        while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
        if (i == raw.size() || raw[i++] != '=') { error = "expected '=' after attribute name"; return false; }
        while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
        if (i == raw.size() || (raw[i] != '"' && raw[i] != '\'')) {
            error = "attribute value must be quoted"; return false;
        }
        const char quote = raw[i++];
        const auto value_begin = i;
        while (i < raw.size() && raw[i] != quote) {
            if (raw[i] == '<') { error = "'<' is not allowed in an attribute value"; return false; }
            ++i;
        }
        if (i == raw.size()) { error = "unterminated attribute value"; return false; }
        if (!out.attrs.emplace(std::move(key), std::string(raw.substr(value_begin, i - value_begin))).second) {
            error = "duplicate attribute"; return false;
        }
        ++i;
    }
    return true;
}

/// The '>' that closes a tag: the first one outside a quoted attribute value. `>` is legal
/// inside a value — only `<` and `&` must be escaped — and the §8.4 `when` DSL writes
/// `apiLevel >= 26`, so scanning for a bare '>' would end the tag mid-value and the rest of
/// the tag would surface as element text.
std::size_t tag_end(std::string_view xml, std::size_t open) {
    for (std::size_t i = open + 1; i < xml.size(); ++i) {
        const char c = xml[i];
        if (c == '"' || c == '\'') {
            const auto close = xml.find(c, i + 1);
            if (close == std::string_view::npos) return std::string_view::npos;
            i = close;
        } else if (c == '>') return i;
    }
    return std::string_view::npos;
}

std::string decode_entities(std::string_view s, bool& ok) {
    std::string result;
    for (std::size_t i = 0; i < s.size();) {
        if (s[i] != '&') { result += s[i++]; continue; }
        const auto end = s.find(';', i + 1);
        if (end == std::string_view::npos) { ok = false; return {}; }
        const auto entity = s.substr(i + 1, end - i - 1);
        if (entity == "amp") result += '&';
        else if (entity == "lt") result += '<';
        else if (entity == "gt") result += '>';
        else if (entity == "quot") result += '"';
        else if (entity == "apos") result += '\'';
        else { ok = false; return {}; }
        i = end + 1;
    }
    return result;
}

const std::string* attr(const Tag& tag, const char* name) {
    const auto found = tag.attrs.find(name);
    return found == tag.attrs.end() ? nullptr : &found->second;
}

std::string str_attr(const Tag& tag, const char* name) {
    const auto* value = attr(tag, name);
    return value ? *value : std::string();
}

bool valid_prefix_name(std::string_view prefix) {
    if (prefix.empty()) return false;
    const auto head = static_cast<unsigned char>(prefix.front());
    if (!std::isalpha(head) && prefix.front() != '_') return false;
    for (std::size_t i = 1; i < prefix.size(); ++i) {
        const auto c = static_cast<unsigned char>(prefix[i]);
        if (!(std::isalnum(c) || prefix[i] == '_' || prefix[i] == '-' || prefix[i] == '.')) return false;
    }
    return true;
}

enum class NameKind { plain, prefixed, malformed };
NameKind split_qname(std::string_view name, std::string_view& prefix) {
    const auto colon = name.find(':');
    if (colon == std::string_view::npos) return NameKind::plain;
    if (colon == 0 || colon + 1 >= name.size() || name.find(':', colon + 1) != std::string_view::npos)
        return NameKind::malformed;
    prefix = name.substr(0, colon);
    if (!valid_prefix_name(prefix)) return NameKind::malformed;
    const auto local = name.substr(colon + 1);
    const auto head = static_cast<unsigned char>(local.front());
    if (!std::isalpha(head) && local.front() != '_') return NameKind::malformed;
    for (std::size_t i = 1; i < local.size(); ++i) {
        const auto c = static_cast<unsigned char>(local[i]);
        if (!(std::isalnum(c) || local[i] == '_' || local[i] == '-' || local[i] == '.')) return NameKind::malformed;
    }
    return NameKind::prefixed;
}

bool is_section_name(const std::string& name) {
    static const std::array<const char*, 10> sections = {"metadata", "assets", "skeletons", "mesh", "materials",
                                                        "cameras", "lights", "animations", "collisions", "scene"};
    return std::find(sections.begin(), sections.end(), name) != sections.end();
}

bool is_stream_element_name(const std::string& name) {
    static const std::array<const char*, 14> names = {
        "positions", "normals", "tangents", "uv0", "uv1", "colors0", "joints0", "weights0", "indices",
        "targetPositions", "targetNormals", "input", "output", "inverseBindMatrices"};
    return std::find(names.begin(), names.end(), name) != names.end();
}

bool normalize_allowed_attr(const std::string& name, const std::string& key) {
    auto in = [&](std::initializer_list<const char*> list) {
        return std::any_of(list.begin(), list.end(), [&](const char* item) { return key == item; });
    };
    if (is_stream_element_name(name)) {
        if (in({"count", "view", "componentType", "normalized", "byteOffset"})) return true;
        return name == "indices" && key == "topology";
    }
    if (name == "g3d") return in({"version", "extensionsUsed", "extensionsRequired"});
    if (name == "metadata" || name == "assets" || name == "skeletons" || name == "mesh" || name == "materials" ||
        name == "cameras" || name == "lights" || name == "animations" || name == "collisions" || name == "scene") {
        if (name == "mesh" && key == "ref") return true;
        return key == "src";
    }
    if (name == "title" || name == "author" || name == "copyright" || name == "description" ||
        name == "createdAt")
        return false;
    if (name == "textureSet") return key == "id";
    if (name == "morph") return key == "count";
    if (name == "generator") return in({"name", "version"});
    if (name == "license") return key == "src";
    if (name == "image") return in({"assetId", "vkFormat", "when", "prefer", "default"});
    if (name == "asset") return in({"id", "type", "src", "kind", "relativePath"});
    if (name == "skeleton") return in({"id", "nodes"});
    if (name == "joint") return in({"id", "parent"});
    if (name == "skin") return in({"id", "skeleton", "maxInfluences"});
    if (name == "bind") return in({"node", "mode"});
    if (name == "pool") return in({"src", "byteLength"});
    if (name == "buffer") return in({"id", "byteOffset", "byteLength", "align"});
    if (name == "bufferView") return in({"id", "buffer", "byteOffset", "byteLength", "byteStride", "target"});
    if (name == "geometry") return key == "id";
    if (name == "quantization") return in({"offset", "scale", "min", "max"});
    if (name == "target") return key == "id";
    if (name == "primitive") return in({"id", "geometry", "material", "skin", "morphWeights"});
    if (name == "material") return in({"id", "name", "alphaMode", "alphaCutoff", "premultiplied", "doubleSided"});
    if (name == "pbr") return key == "workflow";
    if (name == "baseColor") return in({"r", "g", "b", "a", "colorspace"});
    if (name == "metallicRoughness") return false;
    if (name == "metallic" || name == "roughness") return key == "value";
    if (name == "occlusion") return key == "strength";
    if (name == "normal") return key == "scale";
    if (name == "emissive") return in({"r", "g", "b", "strength"});
    if (name == "texture")
        return in({"assetId", "texCoord", "layer", "colorspace", "channel", "channelG", "channelB", "channelA"});
    if (name == "transform") return in({"scale", "offset", "rotation"});
    if (name == "camera") return in({"id", "type", "ref"});
    if (name == "light") return in({"id", "type", "ref"});
    if (name == "yfov" || name == "aspectRatio" || name == "znear" || name == "zfar" || name == "xmag" ||
        name == "ymag" || name == "intensity" || name == "range" || name == "innerConeAngle" ||
        name == "outerConeAngle")
        return key == "value";
    if (name == "color") return in({"r", "g", "b"});
    if (name == "animation") return in({"id", "duration"});
    if (name == "sampler") return key == "id";
    if (name == "channel") return in({"target", "property", "sampler", "interpolation"});
    if (name == "body") return in({"id", "node", "type"});
    if (name == "shape") return in({"type", "radius", "height", "extent", "geometry", "kind", "translation", "rotation", "scale"});
    if (name == "node") return in({"id", "translation", "rotation", "scale"});
    return false;
}

bool allowed_attribute(const std::string& parent, const std::string& name, const std::string& key,
                       bool element_is_top_section) {
    if (name == "mesh") return parent == "node" ? key == "ref" : key == "src";
    if (name == "camera" || name == "light") return parent == "node" ? key == "ref" : (key == "id" || key == "type");
    if (name == "metadata" || name == "scene") return false;
    if (element_is_top_section &&
        (name == "assets" || name == "skeletons" || name == "materials" || name == "cameras" || name == "lights" ||
         name == "animations" || name == "collisions"))
        return key == "src";
    return normalize_allowed_attr(name, key);
}

bool allowed_child(const std::string& parent, const std::string& name) {
    auto in = [&](std::initializer_list<const char*> list) {
        return std::any_of(list.begin(), list.end(), [&](const char* item) { return name == item; });
    };
    if (parent == "g3d") return is_section_name(name);
    if (parent == "metadata") return in({"title", "author", "copyright", "createdAt", "generator", "license", "description"});
    if (parent == "assets") return in({"textureSet", "asset"});
    if (parent == "textureSet") return name == "image";
    if (parent == "skeletons") return in({"skeleton", "skin"});
    if (parent == "skeleton") return in({"joint", "inverseBindMatrices"});
    if (parent == "skin") return name == "bind";
    if (parent == "mesh") return in({"pool", "bufferView", "geometry", "primitive"});
    if (parent == "pool") return name == "buffer";
    if (parent == "geometry")
        return in({"positions", "normals", "tangents", "uv0", "uv1", "colors0", "joints0", "weights0", "indices", "morph"});
    if (parent == "positions") return name == "quantization";
    if (parent == "morph") return in({"target", "targetPositions", "targetNormals"});
    if (parent == "materials") return name == "material";
    if (parent == "material") return name == "pbr";
    if (parent == "pbr") return in({"baseColor", "metallicRoughness", "metallic", "roughness", "occlusion", "normal", "emissive"});
    if (parent == "baseColor" || parent == "metallicRoughness" || parent == "occlusion" ||
        parent == "normal" || parent == "emissive")
        return in({"texture", "transform"});
    if (parent == "cameras") return name == "camera";
    if (parent == "camera") return in({"yfov", "aspectRatio", "znear", "zfar", "xmag", "ymag"});
    if (parent == "lights") return name == "light";
    if (parent == "light") return in({"color", "intensity", "range", "innerConeAngle", "outerConeAngle"});
    if (parent == "animations") return name == "animation";
    if (parent == "animation") return in({"sampler", "channel"});
    if (parent == "sampler") return in({"input", "output"});
    if (parent == "collisions") return name == "body";
    if (parent == "body") return name == "shape";
    if (parent == "scene" || parent == "node") return in({"node", "mesh", "camera", "light"});
    return false;
}

long long int_attr(Document& doc, const Tag& tag, const char* name, long long fallback) {
    const auto* value = attr(tag, name);
    if (!value) return fallback;
    double parsed = 0;
    if (!number_text(*value, parsed) || parsed != std::floor(parsed) ||
        parsed > static_cast<double>(LLONG_MAX) || parsed < -static_cast<double>(LLONG_MAX)) {
        report(doc, tag.line, "<" + tag.name + "> attribute '" + name + "' is not an integer: " + *value);
        return fallback;
    }
    return static_cast<long long>(parsed);
}

bool bool_attr(Document& doc, const Tag& tag, const char* name, bool fallback) {
    const auto* value = attr(tag, name);
    if (!value) return fallback;
    if (*value == "true" || *value == "1") return true;
    if (*value == "false" || *value == "0") return false;
    report(doc, tag.line, "<" + tag.name + "> attribute '" + name + "' is not true, false, 1 or 0: " + *value);
    return fallback;
}

std::vector<std::string> split_list(std::string_view text) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        const auto begin = i;
        while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        if (begin != i) out.emplace_back(text.substr(begin, i - begin));
    }
    return out;
}

/// Records an element's numeric attributes under a lookup key so a rule can find the
/// value later without re-reading the XML: `value` becomes the element itself (`yfov`),
/// any other attribute is qualified by it (`color.r`). Structural attributes are skipped
/// because the model already carries them.
void collect_values(const std::string& prefix, const Tag& tag, std::vector<NamedValue>& out) {
    static const std::array<const char*, 16> skipped = {
        "id", "name", "type", "geometry", "kind", "src", "view", "count", "componentType",
        "normalized", "byteOffset", "byteLength", "byteStride", "target", "assetId", "alphaMode"};
    for (const auto& [key, text] : tag.attrs) {
        if (std::find(skipped.begin(), skipped.end(), std::string(key)) != skipped.end()) continue;
        NamedValue entry;
        entry.key = key == "value" ? prefix : (prefix.empty() ? key : prefix + "." + key);
        entry.text = text;
        entry.has_number = number_text(text, entry.value);
        entry.line = tag.line;
        out.push_back(std::move(entry));
    }
}

Stream make_stream(Document& doc, const Tag& tag) {
    Stream stream;
    stream.name = tag.name;
    stream.line = tag.line;
    stream.view = str_attr(tag, "view");
    stream.component_type = str_attr(tag, "componentType");
    stream.topology = str_attr(tag, "topology");
    stream.count = int_attr(doc, tag, "count", -1);
    stream.byte_offset = int_attr(doc, tag, "byteOffset", 0);
    stream.normalized = bool_attr(doc, tag, "normalized", false);
    return stream;
}

bool contains_name(const std::vector<Stream>& streams, const std::string& name) {
    return std::any_of(streams.begin(), streams.end(),
                       [&](const Stream& s) { return s.name == name; });
}

/// Elements whose text node is the stream's data in ASCII authoring mode. Their token
/// count is collected so BINARY.md §7 can tell "empty" from "written", and FORMAT.md §10
/// can compare it against `count × components`.
bool is_stream_element(const std::string& name) {
    static const std::array<const char*, 14> names = {"positions", "normals", "tangents", "uv0", "uv1",
                                                     "colors0", "joints0", "weights0", "indices",
                                                     "targetPositions", "targetNormals", "input", "output",
                                                     "inverseBindMatrices"};
    return std::find(names.begin(), names.end(), name) != names.end();
}

} // namespace

bool safe_relative_path(std::string_view path, std::string& reason) {
    if (path.empty()) { reason = "empty path"; return false; }
    if (path.find('\\') != std::string_view::npos) { reason = "backslash separator"; return false; }
    if (path.front() == '/') { reason = "absolute path"; return false; }
    const auto first_slash = path.find('/');
    const auto first = path.substr(0, first_slash == std::string_view::npos ? path.size() : first_slash);
    if (first.find(':') != std::string_view::npos) { reason = "URL or drive specifier"; return false; }
    std::size_t start = 0;
    while (start <= path.size()) {
        const auto slash = path.find('/', start);
        const auto part = path.substr(start, slash == std::string_view::npos ? path.size() - start : slash - start);
        if (part == "..") { reason = "'..' path component"; return false; }
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    return true;
}

void report(Document& doc, std::size_t line, std::string message, Diagnostic::Severity severity) {
    doc.diagnostics.push_back({severity, line, std::move(message)});
}

bool number_text(std::string_view text, double& out) {
    if (text.empty()) return false;
    // FORMAT.md §6: dot decimal separator, scientific notation allowed, and nothing else.
    // strtod would accept a '+' prefix, hex floats and the spellings inf/nan, so the
    // spelling is checked before the value is.
    if (text.front() == '+' || text.find('x') != std::string_view::npos ||
        text.find('X') != std::string_view::npos)
        return false;
    const std::string scratch(text);
    char* end = nullptr;
    errno = 0;
    const auto value = std::strtod(scratch.c_str(), &end);
    if (errno == ERANGE || end == scratch.c_str() || *end != '\0') return false;
    if (!std::isfinite(value)) return false;
    out = value;
    return true;
}

bool Document::valid() const noexcept {
    return std::none_of(diagnostics.begin(), diagnostics.end(), [](const Diagnostic& d) {
        return d.severity == Diagnostic::Severity::error;
    });
}

Document parse(std::string_view xml, std::filesystem::path source_path) {
    Document doc;
    doc.source_path = std::move(source_path);
    if (xml.size() > kMaxDocumentBytes)
        report(doc, 1, "document exceeds the 8 MiB limit (FORMAT.md §17)");

    std::vector<Frame> stack;
    std::set<std::string> asset_ids, geometry_ids, primitive_ids, material_ids, node_ids, buffer_ids,
        view_ids, skeleton_ids, joint_ids, skin_ids, camera_ids, light_ids, animation_ids, sampler_ids, body_ids;
    std::vector<Reference> references;
    std::set<std::string> sections;
    std::set<std::string> used_prefixes, required_prefixes;
    const std::vector<std::string> section_order = {"metadata","assets","skeletons","mesh","materials",
                                                    "cameras","lights","animations","collisions","scene"};
    static const std::array<const char*, 9> stream_names = {"positions","normals","tangents","uv0","uv1",
                                                            "colors0","joints0","weights0","indices"};
    static const std::array<const char*, 7> slot_names = {"baseColor","metallicRoughness","metallic",
                                                          "roughness","occlusion","normal","emissive"};
    int last_section = -1;
    bool root_seen = false, root_closed = false, scene_seen = false, node_pushed = false;
    bool depth_aborted = false;
    std::size_t line = 1, i = 0, scene_line = 1;

    auto parent_name = [&]() -> std::string { return stack.empty() ? std::string() : stack.back().name; };
    auto current_node = [&]() -> Node* {
        for (auto it = stack.rbegin(); it != stack.rend(); ++it)
            if (it->name == "node" && it->node_index < doc.nodes.size()) return &doc.nodes[it->node_index];
        return nullptr;
    };
    auto add_view_reference = [&](const Stream& stream) {
        if (!stream.view.empty()) references.push_back({stream.view, "bufferView", stream.line});
    };
    auto prefix_declared = [&](const std::string& prefix, const std::vector<std::string>& current) {
        if (std::find(current.begin(), current.end(), prefix) != current.end()) return true;
        for (const auto& frame : stack)
            if (std::find(frame.namespaces.begin(), frame.namespaces.end(), prefix) != frame.namespaces.end())
                return true;
        return false;
    };
    /// The collected Stream a closing tag belongs to, found by name and opening line in
    /// whichever container is currently open. Text is counted while the element is on the
    /// stack, so this is how it reaches the validator.
    auto stream_slot = [&](const std::string& name, std::size_t opened) -> Stream* {
        auto pick = [](std::vector<Stream>& list, const std::string& n, std::size_t line) -> Stream* {
            for (auto& stream : list) if (stream.name == n && stream.line == line) return &stream;
            return nullptr;
        };
        if (!doc.geometries.empty()) {
            auto& geometry = doc.geometries.back();
            if (auto* stream = pick(geometry.streams, name, opened)) return stream;
            if (auto* stream = pick(geometry.morph_streams, name, opened)) return stream;
        }
        if (!doc.skeletons.empty()) {
            auto& skeleton = doc.skeletons.back();
            if (skeleton.has_inverse_bind && skeleton.inverse_bind.name == name &&
                skeleton.inverse_bind.line == opened)
                return &skeleton.inverse_bind;
        }
        if (!doc.animations.empty() && !doc.animations.back().samplers.empty()) {
            auto& sampler = doc.animations.back().samplers.back();
            if (sampler.has_input && sampler.input.name == name && sampler.input.line == opened)
                return &sampler.input;
            if (sampler.has_output && sampler.output.name == name && sampler.output.line == opened)
                return &sampler.output;
        }
        return nullptr;
    };

    while (i < xml.size()) {
        if (xml[i] == '\n') { ++line; ++i; continue; }
        if (xml[i] != '<') {
            const auto next = xml.find('<', i);
            const auto end = next == std::string_view::npos ? xml.size() : next;
            const auto text = xml.substr(i, end - i);
            if (text.find("]]>") != std::string_view::npos)
                report(doc, line, "']]>' is not allowed in ordinary text");
            bool entities_ok = true;
            const auto decoded = decode_entities(text, entities_ok);
            if (!entities_ok) report(doc, line, "unknown or malformed XML entity");
            if (entities_ok && !stack.empty() && is_stream_element(stack.back().name)) {
                const std::string what = "<" + stack.back().name + ">";
                const std::size_t opened = stack.back().line;
                for (const auto& token : split_list(decoded)) {
                    double unused = 0;
                    if (!number_text(token, unused))
                        report(doc, opened, what + " text value is not a finite number: " + token);
                    else
                        ++stack.back().text_numbers;
                }
            }
            for (char c : text) if (c == '\n') ++line;
            i = end;
            continue;
        }

        if (xml.substr(i, 4) == "<!--") {
            const auto end = xml.find("-->", i + 4);
            if (end == std::string_view::npos) { report(doc, line, "unterminated comment"); break; }
            if (xml.substr(i + 4, end - i - 4).find("--") != std::string_view::npos)
                report(doc, line, "double hyphen is not allowed inside comments");
            for (char c : xml.substr(i, end + 3 - i)) if (c == '\n') ++line;
            i = end + 3;
            continue;
        }
        if (xml.substr(i, 2) == "<?") {
            const auto end = xml.find("?>", i + 2);
            if (end == std::string_view::npos) { report(doc, line, "unterminated processing instruction"); break; }
            auto pi = xml.substr(i + 2, end - i - 2);
            if (!pi.starts_with("xml") || (pi.size() > 3 && !std::isspace(static_cast<unsigned char>(pi[3])))) {
                report(doc, line, "processing instructions are not supported in G3D v1.0");
                const auto v = pi.find("version=");
                if (v != std::string_view::npos) {
                    auto q = pi.find_first_of("\"'", v + 8);
                    if (q != std::string_view::npos) {
                        auto qe = pi.find(pi[q], q + 1);
                        if (qe != std::string_view::npos) doc.version = std::string(pi.substr(q + 1, qe - q - 1));
                    }
                }
            }
            for (char c : xml.substr(i, end + 2 - i)) if (c == '\n') ++line;
            i = end + 2;
            continue;
        }
        if (xml.substr(i, 2) == "<!") {
            report(doc, line, "DOCTYPE and declarations are prohibited (FORMAT.md §2)");
            const auto end = xml.find('>', i + 2);
            if (end == std::string_view::npos) break;
            i = end + 1;
            continue;
        }

        const auto end = tag_end(xml, i);
        if (end == std::string_view::npos) { report(doc, line, "unterminated tag"); break; }
        Tag tag;
        std::string error;
        if (!parse_tag(xml.substr(i + 1, end - i - 1), line, tag, error)) {
            report(doc, line, error);
            i = end + 1;
            continue;
        }

        if (tag.closing) {
            if (stack.empty()) report(doc, line, "closing tag without matching opener: " + tag.name);
            else {
                if (stack.back().name != tag.name)
                    report(doc, line, "mismatched closing tag: " + tag.name + " (expected " + stack.back().name + ")");
                if (stack.back().text_numbers > 0)
                    if (auto* stream = stream_slot(stack.back().name, stack.back().line))
                        stream->ascii_numbers += stack.back().text_numbers;
                stack.pop_back();
            }
            if (stack.empty() && root_seen) root_closed = true;
        } else {
            const bool is_root = !root_seen;
            const std::string parent = parent_name();

            if (!root_seen) {
                root_seen = true;
                if (tag.name != "g3d") report(doc, line, "root element must be <g3d>");
                auto v = tag.attrs.find("version");
                if (v == tag.attrs.end() || v->second.empty()) report(doc, line, "<g3d> requires version=\"1.0\"");
                else if (v->second != "1.0") report(doc, line, "unsupported G3D version: " + v->second);
                else doc.version = v->second;
                for (const auto* flag : {"extensionsUsed", "extensionsRequired"}) {
                    const auto* value = attr(tag, flag);
                    if (!value) continue;
                    const auto entries = split_list(*value);
                    if (entries.empty())
                        report(doc, line, std::string("'<g3d> attribute '") + flag +
                                    "' is declared but lists no extension name");
                    for (const auto& entry : entries) {
                        if (!valid_prefix_name(entry))
                            report(doc, line, std::string("'<g3d> attribute '") + flag +
                                        "' contains an invalid extension name: " + entry);
                        if (std::string_view(flag) == "extensionsUsed") used_prefixes.insert(entry);
                        else required_prefixes.insert(entry);
                    }
                }
                for (const auto& name : required_prefixes) {
                    if (!used_prefixes.contains(name))
                        report(doc, line, "extensionsRequired names '" + name +
                                    "', which is not present in extensionsUsed (FORMAT.md §3)");
                    report(doc, line, "required extension '" + name +
                                "' is not implemented by this reader (FORMAT.md §3)");
                }
            } else if (root_closed || stack.empty()) {
                report(doc, line, "multiple root elements");
            }

            if (!is_root && stack.size() == 1) {
                auto section = std::find(section_order.begin(), section_order.end(), tag.name);
                if (section == section_order.end()) report(doc, line, "unknown top-level section: " + tag.name);
                else {
                    const int index = static_cast<int>(section - section_order.begin());
                    if (!sections.insert(tag.name).second) report(doc, line, "duplicate top-level section: " + tag.name);
                    if (index < last_section) report(doc, line, "top-level sections are out of order");
                    last_section = std::max(last_section, index);
                    if (tag.name == "scene") { scene_seen = true; scene_line = line; }
                }
            }

            bool this_foreign = false;
            bool this_unknown = false;
            if (!stack.empty() && stack.back().external_src) {
                if (!stack.back().external_reported) {
                    report(doc, line, "section <" + stack.back().name +
                                "> declared via src must not contain child elements (FORMAT.md §5)");
                    stack.back().external_reported = true;
                }
                this_unknown = true;
            }
            std::vector<std::string> declared_prefixes;
            for (const auto& [key, value] : tag.attrs) {
                if (key.rfind("xmlns:", 0) != 0) continue;
                const auto prefix = key.substr(6);
                if (!valid_prefix_name(prefix))
                    report(doc, line, "invalid namespace prefix in attribute '" + key + "'");
                else if (value.empty())
                    report(doc, line, "namespace declaration '" + key + "' has an empty URI");
                else
                    declared_prefixes.push_back(prefix);
            }
            if (attr(tag, "xmlns"))
                report(doc, line, "default namespaces (xmlns) are not part of G3D v1.0; use xmlns:prefix (FORMAT.md §3)");

            const bool parent_foreign = !stack.empty() && stack.back().foreign;
            const bool parent_unknown = !stack.empty() && stack.back().unknown;
            if (is_root && tag.name != "g3d") {
                this_unknown = true;
            } else if (!is_root && parent_foreign) {
                this_foreign = true;
            } else if (!is_root && parent_unknown) {
                this_unknown = true;
            } else if (!is_root && tag.name.find(':') != std::string::npos) {
                std::string_view prefix;
                if (split_qname(tag.name, prefix) == NameKind::malformed) {
                    report(doc, line, "malformed prefixed element name: " + tag.name);
                    this_unknown = true;
                } else {
                    const std::string p(prefix);
                    if (!prefix_declared(p, declared_prefixes)) {
                        report(doc, line, "element <" + tag.name + "> uses undeclared namespace prefix '" + p +
                                    "' (FORMAT.md §3)");
                        this_unknown = true;
                    } else if (!used_prefixes.contains(p)) {
                        report(doc, line, "element <" + tag.name + "> uses prefix '" + p +
                                    "', which is not listed in extensionsUsed (FORMAT.md §3)");
                        this_unknown = true;
                    } else {
                        this_foreign = true;
                    }
                }
            } else if (!is_root) {
                const bool top_section = stack.size() == 1;
                if (!top_section && !allowed_child(parent, tag.name)) {
                    report(doc, line, "element <" + tag.name + "> is not allowed inside <" + parent +
                                "> (FORMAT.md §2-§16)");
                    this_unknown = true;
                } else if (top_section && !is_section_name(tag.name)) {
                    this_unknown = true; // already reported as an unknown top-level section
                }
            }

            if (!this_foreign && !this_unknown) {
                for (const auto& [key, value] : tag.attrs) {
                    (void)value;
                    if (key.rfind("xmlns:", 0) == 0 || key == "xmlns") continue;
                    if (key.find(':') != std::string::npos) {
                        std::string_view prefix;
                        if (split_qname(key, prefix) == NameKind::malformed) {
                            report(doc, line, "malformed prefixed attribute name: " + key);
                            continue;
                        }
                        const std::string p(prefix);
                        if (!prefix_declared(p, declared_prefixes))
                            report(doc, line, "attribute '" + key + "' uses undeclared namespace prefix '" + p +
                                        "' (FORMAT.md §3)");
                        else if (!used_prefixes.contains(p))
                            report(doc, line, "attribute '" + key + "' uses prefix '" + p +
                                        "', which is not listed in extensionsUsed (FORMAT.md §3)");
                    } else if (!allowed_attribute(parent, tag.name, key, stack.size() == 1)) {
                        report(doc, line, "<" + tag.name + "> has unknown attribute '" + key +
                                    "' (FORMAT.md §3)");
                    }
                }
            }

            // ---- collection ------------------------------------------------------
            if (!this_foreign && !this_unknown) {
            if (tag.name == "asset") {
                const auto id = tag.attrs.find("id");
                const auto type = tag.attrs.find("type");
                const auto src = tag.attrs.find("src");
                if (id == tag.attrs.end() || id->second.empty()) report(doc, line, "<asset> requires a non-empty id");
                else if (!asset_ids.insert(id->second).second) report(doc, line, "duplicate asset id: " + id->second);
                if (type == tag.attrs.end() || type->second != "texture")
                    report(doc, line, "<asset> type must be texture in v1.0");
                if (src == tag.attrs.end() || src->second.empty()) report(doc, line, "<asset> requires src");
                for (const auto* duplicated : {"width", "height", "depth", "format", "srgb", "layers", "levelCount"})
                    if (attr(tag, duplicated))
                        report(doc, line, std::string("<asset> must not state '") + duplicated +
                                    "'; the KTX2 header is authoritative (FORMAT.md §8.2)");
                Asset asset;
                if (id != tag.attrs.end()) asset.id = id->second;
                if (type != tag.attrs.end()) asset.type = type->second;
                if (src != tag.attrs.end()) asset.file = src->second;
                if (const auto* kind = attr(tag, "kind")) asset.kind = *kind;
                asset.relative_path = bool_attr(doc, tag, "relativePath", true);
                asset.line = line;
                if (asset.relative_path && !asset.file.empty()) {
                    std::string reason;
                    if (!safe_relative_path(asset.file, reason))
                        report(doc, line, "asset '" + asset.id + "' src '" + asset.file +
                                    "' violates the path policy: " + reason + " (FORMAT.md §5)");
                }
                doc.assets.push_back(std::move(asset));
            }

            if (tag.name == "textureSet") {
                // A set shares the asset ID category: a material slot addresses the set,
                // an <image> addresses one codec variant of it.
                const auto id = tag.attrs.find("id");
                if (id == tag.attrs.end() || id->second.empty()) report(doc, line, "<textureSet> requires a non-empty id");
                else if (!asset_ids.insert(id->second).second) report(doc, line, "duplicate asset id: " + id->second);
                TextureSet set;
                if (id != tag.attrs.end()) set.id = id->second;
                set.line = line;
                doc.texture_sets.push_back(std::move(set));
            }
            if (tag.name == "image" && parent == "textureSet" && !doc.texture_sets.empty()) {
                TextureVariant image;
                image.asset_id = str_attr(tag, "assetId");
                image.vk_format = str_attr(tag, "vkFormat");
                image.when = str_attr(tag, "when");
                image.prefer = str_attr(tag, "prefer");
                if (attr(tag, "default")) {
                    image.has_default = true;
                    image.is_default = bool_attr(doc, tag, "default", false);
                }
                image.line = line;
                doc.texture_sets.back().images.push_back(std::move(image));
            }

            const auto section_src = std::array<const char*, 10>{"mesh","animations","collisions","materials",
                                                                "assets","skeletons","cameras","lights","pool","license"};
            if (std::find(section_src.begin(), section_src.end(), std::string(tag.name)) != section_src.end())
                if (const auto* src = attr(tag, "src")) {
                    doc.external_files.push_back(*src);
                    doc.external_sections.push_back({tag.name, *src, line});
                    std::string reason;
                    if (!safe_relative_path(*src, reason))
                        report(doc, line, "<" + tag.name + "> src '" + *src +
                                    "' violates the path policy: " + reason + " (FORMAT.md §5)");
                }

            if (tag.name == "pool" && parent == "mesh") {
                if (doc.pool.present) report(doc, line, "<mesh> already declares a <pool>");
                else {
                    doc.pool.present = true;
                    doc.pool.src = str_attr(tag, "src");
                    doc.pool.byte_length = int_attr(doc, tag, "byteLength", -1);
                    doc.pool.line = line;
                }
            }
            if (tag.name == "buffer" && parent == "pool") {
                Buffer buffer;
                buffer.id = str_attr(tag, "id");
                buffer.byte_offset = int_attr(doc, tag, "byteOffset", -1);
                buffer.byte_length = int_attr(doc, tag, "byteLength", -1);
                buffer.align = int_attr(doc, tag, "align", 1); // BINARY.md §4: absent means no extra requirement
                buffer.line = line;
                if (buffer.id.empty()) report(doc, line, "<buffer> requires id");
                else if (!buffer_ids.insert(buffer.id).second) report(doc, line, "duplicate buffer id: " + buffer.id);
                doc.buffers.push_back(std::move(buffer));
            }
            if (tag.name == "bufferView") {
                BufferView view;
                view.id = str_attr(tag, "id");
                view.buffer = str_attr(tag, "buffer");
                view.byte_offset = int_attr(doc, tag, "byteOffset", -1);
                view.byte_length = int_attr(doc, tag, "byteLength", -1);
                view.byte_stride = int_attr(doc, tag, "byteStride", 0);
                if (const auto* target = attr(tag, "target")) view.target = *target;
                view.line = line;
                if (view.id.empty()) report(doc, line, "<bufferView> requires id");
                else if (!view_ids.insert(view.id).second) report(doc, line, "duplicate bufferView id: " + view.id);
                if (!view.buffer.empty()) references.push_back({view.buffer, "buffer", line});
                doc.views.push_back(std::move(view));
            }

            if (tag.name == "geometry" && parent == "mesh") {
                Geometry geometry;
                geometry.id = str_attr(tag, "id");
                geometry.line = line;
                if (geometry.id.empty()) report(doc, line, "<geometry> requires id");
                else if (!geometry_ids.insert(geometry.id).second) report(doc, line, "duplicate geometry id: " + geometry.id);
                doc.geometries.push_back(std::move(geometry));
            }
            if (parent == "geometry" && std::find(stream_names.begin(), stream_names.end(), std::string(tag.name))
                                          != stream_names.end()) {
                if (doc.geometries.empty()) report(doc, line, "<" + tag.name + "> appears outside <geometry>");
                else {
                    auto& geometry = doc.geometries.back();
                    if (contains_name(geometry.streams, tag.name))
                        report(doc, line, "duplicate <" + tag.name + "> stream in <geometry id=\"" + geometry.id + "\">");
                    auto stream = make_stream(doc, tag);
                    add_view_reference(stream);
                    geometry.streams.push_back(std::move(stream));
                }
            }
            if (tag.name == "quantization") {
                Stream* positions = nullptr;
                if (parent == "positions" && !doc.geometries.empty())
                    for (auto& stream : doc.geometries.back().streams)
                        if (stream.name == "positions") positions = &stream;
                if (!positions) report(doc, line, "<quantization> is only valid inside <positions>");
                else {
                    if (positions->has_quantization)
                        report(doc, line, "<positions> already declares <quantization>");
                    positions->has_quantization = true;
                    collect_values("", tag, positions->quantization);
                }
            }
            if (tag.name == "morph" && parent == "geometry" && !doc.geometries.empty()) {
                auto& geometry = doc.geometries.back();
                if (geometry.has_morph) report(doc, line, "<geometry> already declares a <morph>");
                geometry.has_morph = true;
                geometry.morph_line = line;
                geometry.morph_count = int_attr(doc, tag, "count", -1);
            }
            if (parent == "morph" && !doc.geometries.empty()) {
                auto& geometry = doc.geometries.back();
                if (tag.name == "target") {
                    const auto id = str_attr(tag, "id");
                    if (id.empty()) report(doc, line, "<target> requires id");
                    else if (std::find(geometry.morph_targets.begin(), geometry.morph_targets.end(), id) !=
                             geometry.morph_targets.end())
                        report(doc, line, "duplicate morph target id: " + id);
                    else geometry.morph_targets.push_back(id);
                }
                if (tag.name == "targetPositions" || tag.name == "targetNormals") {
                    if (contains_name(geometry.morph_streams, tag.name))
                        report(doc, line, "duplicate <" + tag.name + "> in <morph>");
                    auto stream = make_stream(doc, tag);
                    add_view_reference(stream);
                    geometry.morph_streams.push_back(std::move(stream));
                }
            }
            if (tag.name == "primitive") {
                Primitive primitive;
                primitive.id = str_attr(tag, "id");
                primitive.geometry = str_attr(tag, "geometry");
                primitive.material = str_attr(tag, "material");
                primitive.skin = str_attr(tag, "skin");
                primitive.morph_weight_count = static_cast<long long>(split_list(str_attr(tag, "morphWeights")).size());
                primitive.line = line;
                if (primitive.id.empty()) report(doc, line, "<primitive> requires id");
                else if (!primitive_ids.insert(primitive.id).second) report(doc, line, "duplicate primitive id: " + primitive.id);
                if (primitive.geometry.empty()) report(doc, line, "<primitive> requires geometry");
                else references.push_back({primitive.geometry, "geometry", line});
                if (primitive.material.empty()) report(doc, line, "<primitive> requires material");
                else references.push_back({primitive.material, "material", line});
                if (!primitive.skin.empty()) references.push_back({primitive.skin, "skin", line});
                doc.primitives.push_back(std::move(primitive));
            }

            if (tag.name == "skeleton" && parent == "skeletons") {
                Skeleton skeleton;
                skeleton.id = str_attr(tag, "id");
                skeleton.line = line;
                if (skeleton.id.empty()) report(doc, line, "<skeleton> requires id");
                else if (!skeleton_ids.insert(skeleton.id).second) report(doc, line, "duplicate skeleton id: " + skeleton.id);
                for (auto& joint : split_list(str_attr(tag, "nodes"))) {
                    references.push_back({joint, "joint", line});
                    skeleton.nodes.push_back(std::move(joint));
                }
                doc.skeletons.push_back(std::move(skeleton));
            }
            if (tag.name == "joint" && parent == "skeleton" && !doc.skeletons.empty()) {
                Joint joint;
                joint.id = str_attr(tag, "id");
                joint.line = line;
                if (const auto* value = attr(tag, "parent")) { joint.parent = *value; joint.has_parent = true; }
                if (joint.id.empty()) report(doc, line, "<joint> requires id");
                else {
                    if (!joint_ids.insert(joint.id).second)
                        report(doc, line, "duplicate joint id: " + joint.id);
                    references.push_back({joint.id, "node", line});
                }
                doc.skeletons.back().joints.push_back(std::move(joint));
            }
            if (tag.name == "inverseBindMatrices" && parent == "skeleton" && !doc.skeletons.empty()) {
                auto& skeleton = doc.skeletons.back();
                if (skeleton.has_inverse_bind) report(doc, line, "<skeleton> already declares <inverseBindMatrices>");
                skeleton.has_inverse_bind = true;
                skeleton.inverse_bind = make_stream(doc, tag);
                skeleton.inverse_bind.name = "inverseBindMatrices";
                add_view_reference(skeleton.inverse_bind);
            }
            if (tag.name == "skin" && parent == "skeletons") {
                Skin skin;
                skin.id = str_attr(tag, "id");
                skin.skeleton = str_attr(tag, "skeleton");
                skin.max_influences = str_attr(tag, "maxInfluences");
                skin.line = line;
                if (skin.id.empty()) report(doc, line, "<skin> requires id");
                else if (!skin_ids.insert(skin.id).second) report(doc, line, "duplicate skin id: " + skin.id);
                if (!skin.skeleton.empty()) references.push_back({skin.skeleton, "skeleton", line});
                doc.skins.push_back(std::move(skin));
            }
            if (tag.name == "bind" && parent == "skin" && !doc.skins.empty()) {
                Bind bind;
                bind.node = str_attr(tag, "node");
                if (const auto* value = attr(tag, "mode")) bind.mode = *value;
                bind.line = line;
                if (!bind.node.empty()) references.push_back({bind.node, "node", line});
                doc.skins.back().binds.push_back(std::move(bind));
            }

            if (tag.name == "material" && parent == "materials") {
                Material material;
                material.id = str_attr(tag, "id");
                material.name = str_attr(tag, "name");
                if (const auto* value = attr(tag, "alphaMode")) material.alpha_mode = *value;
                material.has_alpha_cutoff = attr(tag, "alphaCutoff") != nullptr;
                bool_attr(doc, tag, "premultiplied", false);
                bool_attr(doc, tag, "doubleSided", false);
                collect_values("", tag, material.values);
                material.line = line;
                if (material.id.empty()) report(doc, line, "<material> requires id");
                else if (!material_ids.insert(material.id).second) report(doc, line, "duplicate material id: " + material.id);
                doc.materials.push_back(std::move(material));
            }
            if (!doc.materials.empty() && (parent == "material" || parent == "pbr") &&
                std::find(slot_names.begin(), slot_names.end(), std::string(tag.name)) != slot_names.end())
                collect_values(tag.name, tag, doc.materials.back().values);
            if (tag.name == "pbr" && parent == "material" && !doc.materials.empty())
                if (const auto* value = attr(tag, "workflow")) doc.materials.back().workflow = *value;
            if (tag.name == "texture" && !doc.materials.empty() &&
                std::find(slot_names.begin(), slot_names.end(), std::string(parent)) != slot_names.end()) {
                TextureSlot slot;
                slot.asset_id = str_attr(tag, "assetId");
                slot.colorspace = str_attr(tag, "colorspace");
                slot.slot = parent;
                slot.tex_coord = int_attr(doc, tag, "texCoord", -1);
                slot.layer = attr(tag, "layer") ? int_attr(doc, tag, "layer", -1) : -1;
                if (const auto* value = attr(tag, "channel")) {
                    slot.has_channel = true;
                    slot.channel = *value;
                }
                if (const auto* value = attr(tag, "channelG")) {
                    slot.has_channel_g = true;
                    slot.channel_g = *value;
                }
                if (const auto* value = attr(tag, "channelB")) {
                    slot.has_channel_b = true;
                    slot.channel_b = *value;
                }
                if (const auto* value = attr(tag, "channelA")) {
                    slot.has_channel_a = true;
                    slot.channel_a = *value;
                }
                slot.line = line;
                doc.materials.back().slots.push_back(std::move(slot));
            }

            if (tag.name == "camera") {
                if (parent == "cameras") {
                    Camera camera;
                    camera.id = str_attr(tag, "id");
                    camera.type = str_attr(tag, "type");
                    camera.line = line;
                    if (camera.id.empty()) report(doc, line, "<camera> requires id");
                    else if (!camera_ids.insert(camera.id).second) report(doc, line, "duplicate camera id: " + camera.id);
                    doc.cameras.push_back(std::move(camera));
                } else if (parent == "node") {
                    const auto ref = str_attr(tag, "ref");
                    if (ref.empty()) report(doc, line, "<node><camera> requires ref");
                    else if (auto* node = current_node()) {
                        node->camera_refs.push_back(ref);
                        references.push_back({ref, "camera", line});
                    }
                }
            } else if (tag.name == "light") {
                if (parent == "lights") {
                    Light light;
                    light.id = str_attr(tag, "id");
                    light.type = str_attr(tag, "type");
                    light.line = line;
                    if (light.id.empty()) report(doc, line, "<light> requires id");
                    else if (!light_ids.insert(light.id).second) report(doc, line, "duplicate light id: " + light.id);
                    doc.lights.push_back(std::move(light));
                } else if (parent == "node") {
                    const auto ref = str_attr(tag, "ref");
                    if (ref.empty()) report(doc, line, "<node><light> requires ref");
                    else if (auto* node = current_node()) {
                        node->light_refs.push_back(ref);
                        references.push_back({ref, "light", line});
                    }
                }
            }
            if (parent == "camera" && !doc.cameras.empty()) collect_values(tag.name, tag, doc.cameras.back().values);
            if (parent == "light" && !doc.lights.empty()) collect_values(tag.name, tag, doc.lights.back().values);

            if (tag.name == "animation" && parent == "animations") {
                Animation animation;
                animation.id = str_attr(tag, "id");
                animation.line = line;
                if (const auto* value = attr(tag, "duration")) {
                    animation.has_duration = true;
                    if (!number_text(*value, animation.duration))
                        report(doc, line, "<animation> attribute 'duration' is not a number: " + *value);
                }
                if (animation.id.empty()) report(doc, line, "<animation> requires id");
                else if (!animation_ids.insert(animation.id).second) report(doc, line, "duplicate animation id: " + animation.id);
                doc.animations.push_back(std::move(animation));
            }
            if (tag.name == "sampler" && parent == "animation" && !doc.animations.empty()) {
                Sampler sampler;
                sampler.id = str_attr(tag, "id");
                sampler.line = line;
                if (sampler.id.empty()) report(doc, line, "<sampler> requires id");
                else if (!sampler_ids.insert(sampler.id).second) report(doc, line, "duplicate sampler id: " + sampler.id);
                doc.animations.back().samplers.push_back(std::move(sampler));
            }
            if ((tag.name == "input" || tag.name == "output") && parent == "sampler" &&
                !doc.animations.empty() && !doc.animations.back().samplers.empty()) {
                auto& sampler = doc.animations.back().samplers.back();
                auto stream = make_stream(doc, tag);
                add_view_reference(stream);
                if (tag.name == "input") {
                    if (sampler.has_input) report(doc, line, "<sampler> already declares <input>");
                    sampler.has_input = true;
                    sampler.input = std::move(stream);
                } else {
                    if (sampler.has_output) report(doc, line, "<sampler> already declares <output>");
                    sampler.has_output = true;
                    sampler.output = std::move(stream);
                }
            }
            if (tag.name == "channel" && parent == "animation" && !doc.animations.empty()) {
                Channel channel;
                channel.target = str_attr(tag, "target");
                channel.property = str_attr(tag, "property");
                channel.sampler = str_attr(tag, "sampler");
                if (const auto* value = attr(tag, "interpolation")) channel.interpolation = *value;
                channel.line = line;
                if (!channel.sampler.empty()) references.push_back({channel.sampler, "sampler", line});
                doc.animations.back().channels.push_back(std::move(channel));
            }

            if (tag.name == "body" && parent == "collisions") {
                Body body;
                body.id = str_attr(tag, "id");
                body.node = str_attr(tag, "node");
                body.type = str_attr(tag, "type");
                body.line = line;
                if (body.id.empty()) report(doc, line, "<body> requires id");
                else if (!body_ids.insert(body.id).second) report(doc, line, "duplicate body id: " + body.id);
                if (!body.node.empty()) references.push_back({body.node, "node", line});
                doc.bodies.push_back(std::move(body));
            }
            if (tag.name == "shape" && parent == "body" && !doc.bodies.empty()) {
                Shape shape;
                shape.type = str_attr(tag, "type");
                shape.geometry = str_attr(tag, "geometry");
                shape.kind = str_attr(tag, "kind");
                shape.line = line;
                collect_values("", tag, shape.values);
                if (!shape.geometry.empty()) references.push_back({shape.geometry, "geometry", line});
                doc.bodies.back().shapes.push_back(std::move(shape));
            }

            if (tag.name == "node" && (parent == "scene" || parent == "node")) {
                Node node;
                node.id = str_attr(tag, "id");
                node.depth = stack.size() + 1;
                node.line = line;
                collect_values("", tag, node.values);
                if (node.id.empty()) report(doc, line, "<node> requires id");
                else if (!node_ids.insert(node.id).second) report(doc, line, "duplicate node id: " + node.id);
                doc.nodes.push_back(node);
                node_pushed = true;
            } else {
                node_pushed = false;
            }
            if (tag.name == "mesh" && parent == "node") {
                const auto ref = str_attr(tag, "ref");
                if (ref.empty()) report(doc, line, "<node><mesh> requires ref");
                else if (auto* node = current_node()) {
                    node->mesh_ref = ref;
                    references.push_back({ref, "primitive", line});
                }
            }
            if (tag.name == "channel")
                if (const auto* value = attr(tag, "target")) references.push_back({*value, "target", line});
            if (const auto* value = attr(tag, "assetId")) references.push_back({*value, "asset", line});
            } // !this_foreign && !this_unknown

            Frame frame{tag.name, line, SIZE_MAX};
            frame.foreign = this_foreign;
            frame.unknown = this_unknown;
            static const std::array<const char*, 10> section_src_names = {"mesh","animations","collisions","materials",
                                                                          "assets","skeletons","cameras","lights","pool","license"};
            frame.external_src = (std::find(section_src_names.begin(), section_src_names.end(), tag.name) != section_src_names.end()) &&
                                 (attr(tag, "src") != nullptr) && tag.name != "pool";
            frame.namespaces = std::move(declared_prefixes);
            if (tag.name == "node" && node_pushed) frame.node_index = doc.nodes.size() - 1;
            if (!tag.self_closing) {
                if (stack.size() >= kMaxDepth) {
                    report(doc, line, "XML nesting depth exceeds the limit of " +
                                std::to_string(kMaxDepth) + " (FORMAT.md §17)");
                    depth_aborted = true;
                    break;
                }
                stack.push_back(std::move(frame));
                doc.max_depth = std::max(doc.max_depth, stack.size());
            } else if (stack.empty() && root_seen) root_closed = true;
        }
        for (char c : xml.substr(i, end + 1 - i)) if (c == '\n') ++line;
        i = end + 1;
    }

    if (!root_seen) report(doc, 1, "document has no root element");
    if (!stack.empty() && !depth_aborted)
        report(doc, stack.back().line, "unclosed tag: " + stack.back().name);
    if (!scene_seen) report(doc, 1, "required <scene> section is missing");
    else if (doc.nodes.empty()) report(doc, scene_line, "<scene> must contain at least one <node>");
    if (doc.max_depth > kMaxDepth)
        report(doc, 1, "XML nesting depth exceeds the limit of " + std::to_string(kMaxDepth) + " (FORMAT.md §17)");

    for (const auto& reference : references) {
        const auto& id = reference.id;
        bool found = false;
        if (reference.kind == "asset") found = asset_ids.contains(id);
        else if (reference.kind == "geometry") found = geometry_ids.contains(id);
        else if (reference.kind == "material") found = material_ids.contains(id);
        else if (reference.kind == "primitive") found = primitive_ids.contains(id);
        else if (reference.kind == "node") found = node_ids.contains(id);
        else if (reference.kind == "joint") found = joint_ids.contains(id);
        else if (reference.kind == "buffer") found = buffer_ids.contains(id);
        else if (reference.kind == "bufferView") found = view_ids.contains(id);
        else if (reference.kind == "skeleton") found = skeleton_ids.contains(id);
        else if (reference.kind == "skin") found = skin_ids.contains(id);
        else if (reference.kind == "camera") found = camera_ids.contains(id);
        else if (reference.kind == "light") found = light_ids.contains(id);
        else if (reference.kind == "sampler") found = sampler_ids.contains(id);
        else if (reference.kind == "target") found = node_ids.contains(id) || primitive_ids.contains(id);
        if (!found) report(doc, reference.line, "reference points to unknown " + reference.kind + " id: " + id);
    }

    validate(doc);
    return doc;
}

void merge_external_document(Document& doc, const Document& external) {
    doc.assets.insert(doc.assets.end(), external.assets.begin(), external.assets.end());
    doc.texture_sets.insert(doc.texture_sets.end(), external.texture_sets.begin(), external.texture_sets.end());
    doc.geometries.insert(doc.geometries.end(), external.geometries.begin(), external.geometries.end());
    doc.primitives.insert(doc.primitives.end(), external.primitives.begin(), external.primitives.end());
    if (external.pool.present && !doc.pool.present) doc.pool = external.pool;
    else if (external.pool.present && doc.pool.present) { /* leave duplicate to be caught later */ }
    doc.buffers.insert(doc.buffers.end(), external.buffers.begin(), external.buffers.end());
    doc.views.insert(doc.views.end(), external.views.begin(), external.views.end());
    doc.skeletons.insert(doc.skeletons.end(), external.skeletons.begin(), external.skeletons.end());
    doc.skins.insert(doc.skins.end(), external.skins.begin(), external.skins.end());
    doc.materials.insert(doc.materials.end(), external.materials.begin(), external.materials.end());
    doc.cameras.insert(doc.cameras.end(), external.cameras.begin(), external.cameras.end());
    doc.lights.insert(doc.lights.end(), external.lights.begin(), external.lights.end());
    doc.animations.insert(doc.animations.end(), external.animations.begin(), external.animations.end());
    doc.bodies.insert(doc.bodies.end(), external.bodies.begin(), external.bodies.end());
    doc.nodes.insert(doc.nodes.end(), external.nodes.begin(), external.nodes.end());
}

void check_ktx2_assets(Document& doc) {
    if (!doc.valid()) return;
    for (const auto& asset : doc.assets) {
        if (asset.file.empty()) continue;
        if (asset.file.size() < 5 || asset.file.compare(asset.file.size() - 5, 5, ".ktx2") != 0) continue;
        std::string reason;
        if (!safe_relative_path(asset.file, reason)) continue;
        const auto ktx_path = doc.source_path.parent_path() / asset.file;
        std::ifstream ktx(ktx_path, std::ios::binary);
        if (!ktx) continue;
        std::vector<unsigned char> header(76);
        ktx.read(reinterpret_cast<char*>(header.data()), 76);
        if (ktx.gcount() < 76) {
            report(doc, asset.line, "KTX2 file '" + ktx_path.string() + "' is truncated");
            continue;
        }
        static const unsigned char magic[12] = {0xAB,'K','T','X',' ','2','0','\0',0x0D,0x0A,0x1A,0x0A};
        if (std::memcmp(header.data(), magic, 12) != 0) {
            report(doc, asset.line, "KTX2 file '" + ktx_path.string() + "' has a bad identifier");
            continue;
        }
        auto u32 = [&](std::size_t off) {
            return static_cast<uint32_t>(header[off]) |
                   (static_cast<uint32_t>(header[off+1]) << 8) |
                   (static_cast<uint32_t>(header[off+2]) << 16) |
                   (static_cast<uint32_t>(header[off+3]) << 24);
        };
        const uint32_t supercompression = u32(44);
        const uint32_t level_count = u32(40);
        const uint32_t pixel_width = u32(20);
        if (supercompression != 0)
            report(doc, asset.line, "KTX2 file '" + ktx_path.string() + "' uses supercompression (only NONE is allowed)");
        if (level_count == 0 || pixel_width == 0)
            report(doc, asset.line, "KTX2 file '" + ktx_path.string() + "' has invalid dimensions or level count");
    }
}

Document load(const std::filesystem::path& path) {
    std::error_code size_error;
    const auto file_size = std::filesystem::file_size(path, size_error);
    if (!size_error && file_size > kMaxDocumentBytes) {
        Document doc;
        doc.source_path = path;
        report(doc, 1, "document exceeds the 8 MiB limit (FORMAT.md §17)");
        return doc;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        Document doc;
        doc.source_path = path;
        report(doc, 1, "cannot open file: " + path.string());
        return doc;
    }
    std::ostringstream content;
    content << file.rdbuf();
    std::string xml = content.str();
    auto first = parse(xml, path);

    // If the document uses external XML sections, inline them before the real parse so
    // that cross-references resolve in a single pass (FORMAT.md §5).
    if (!first.external_sections.empty()) {
        // Validate path policy / existence first using the recorded sections.
        bool ok = true;
        std::map<std::string, std::string> section_text;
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
            if (section.src.size() < 4 || section.src.compare(section.src.size() - 4, 4, ".g3d") != 0) continue;
            const auto ext_path = path.parent_path() / section.src;
            std::error_code size_error;
            const auto ext_size = std::filesystem::file_size(ext_path, size_error);
            if (size_error || ext_size > kMaxDocumentBytes) {
                report(first, section.line, "cannot open external section '" + ext_path.string() + "'");
                ok = false;
                continue;
            }
            std::ifstream ext_file(ext_path, std::ios::binary);
            if (!ext_file) {
                report(first, section.line, "cannot open external section '" + ext_path.string() + "'");
                ok = false;
                continue;
            }
            std::ostringstream ext_content;
            ext_content << ext_file.rdbuf();
            std::string text = ext_content.str();
            const auto decl = text.find("<?xml");
            if (decl == 0) {
                const auto end_decl = text.find("?>");
                if (end_decl != std::string::npos) text.erase(0, end_decl + 2);
            }
            // Recursion check: an external section must not itself use src.
            if (text.find("src=") != std::string::npos) {
                report(first, section.line, "external section '" + section.src +
                                            "' must not itself use src (FORMAT.md §5)");
                ok = false;
                continue;
            }
            section_text[section.src] = text;
        }

        if (ok) {
            // Inline each external section into the main XML.
            for (const auto& section : first.external_sections) {
                if (section.name == "pool" || section.name == "license") continue;
                if (section.src.empty()) continue;
                auto found_text = section_text.find(section.src);
                if (found_text == section_text.end()) continue;
                // Replace the section's (self-closing or empty) tag with the file contents.
                std::string pattern = "<" + section.name + "\\b[^>]*\\bsrc=\"" + section.src + "\"[^>]*/?>";
                std::regex re(pattern);
                xml = std::regex_replace(xml, re, found_text->second);
            }
            auto doc = parse(xml, path);
            check_ktx2_assets(doc);
            if (doc.valid() && doc.pool.present) validate_pool_bytes(doc);
            return doc;
        }
        // Fall through: return the (invalid) first parse.
        if (first.valid() && first.pool.present) validate_pool_bytes(first);
        return first;
    }

    check_ktx2_assets(first);
    if (first.valid() && first.pool.present) validate_pool_bytes(first);
    return first;
}

} // namespace g3d
