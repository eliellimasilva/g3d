#include "g3d/model.hpp"

#include "internal.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace g3d {
namespace {

constexpr double kUnitTolerance = 1e-4;
constexpr double kWeightTolerance = 1e-4;
constexpr double kQuantizationTolerance = 1e-6;

int component_size(const std::string& type) {
    if (type == "float32" || type == "uint32") return 4;
    if (type == "int16" || type == "uint16") return 2;
    if (type == "int8" || type == "uint8") return 1;
    return 0;
}

long long fixed_components(const std::string& name) {
    if (name == "positions" || name == "normals" || name == "targetPositions" ||
        name == "targetNormals")
        return 3;
    if (name == "tangents" || name == "joints0" || name == "weights0") return 4;
    if (name == "uv0" || name == "uv1") return 2;
    if (name == "indices") return 1;
    if (name == "inverseBindMatrices") return 16;
    return 0; // colors0 (3 or 4) and animation streams (property-dependent)
}

bool add_u64(uint64_t a, uint64_t b, uint64_t& out) {
    if (a > std::numeric_limits<uint64_t>::max() - b) return false;
    out = a + b;
    return true;
}

bool mul_u64(uint64_t a, uint64_t b, uint64_t& out) {
    if (a != 0 && b > std::numeric_limits<uint64_t>::max() / a) return false;
    out = a * b;
    return true;
}

uint16_t read_u16(const std::vector<uint8_t>& data, uint64_t offset) {
    return static_cast<uint16_t>(data[offset] | (static_cast<uint16_t>(data[offset + 1]) << 8));
}

uint32_t read_u32(const std::vector<uint8_t>& data, uint64_t offset) {
    return static_cast<uint32_t>(data[offset]) |
           (static_cast<uint32_t>(data[offset + 1]) << 8) |
           (static_cast<uint32_t>(data[offset + 2]) << 16) |
           (static_cast<uint32_t>(data[offset + 3]) << 24);
}

int16_t read_i16(const std::vector<uint8_t>& data, uint64_t offset) {
    return std::bit_cast<int16_t>(read_u16(data, offset));
}

int8_t read_i8(const std::vector<uint8_t>& data, uint64_t offset) {
    return std::bit_cast<int8_t>(data[offset]);
}

float read_f32(const std::vector<uint8_t>& data, uint64_t offset) {
    return std::bit_cast<float>(read_u32(data, offset));
}

const BufferView* find_view(const Document& doc, const std::string& id) {
    const auto found = std::find_if(doc.views.begin(), doc.views.end(),
                                    [&](const BufferView& v) { return v.id == id; });
    return found == doc.views.end() ? nullptr : &*found;
}

const Buffer* find_buffer(const Document& doc, const std::string& id) {
    const auto found = std::find_if(doc.buffers.begin(), doc.buffers.end(),
                                    [&](const Buffer& b) { return b.id == id; });
    return found == doc.buffers.end() ? nullptr : &*found;
}

const Geometry* find_geometry(const Document& doc, const std::string& id) {
    const auto found = std::find_if(doc.geometries.begin(), doc.geometries.end(),
                                    [&](const Geometry& g) { return g.id == id; });
    return found == doc.geometries.end() ? nullptr : &*found;
}

const Skin* find_skin(const Document& doc, const std::string& id) {
    const auto found = std::find_if(doc.skins.begin(), doc.skins.end(),
                                    [&](const Skin& s) { return s.id == id; });
    return found == doc.skins.end() ? nullptr : &*found;
}

const Skeleton* find_skeleton(const Document& doc, const std::string& id) {
    const auto found = std::find_if(doc.skeletons.begin(), doc.skeletons.end(),
                                    [&](const Skeleton& s) { return s.id == id; });
    return found == doc.skeletons.end() ? nullptr : &*found;
}

const Stream* find_stream(const Geometry& geometry, const std::string& name) {
    const auto found = std::find_if(geometry.streams.begin(), geometry.streams.end(),
                                    [&](const Stream& s) { return s.name == name; });
    return found == geometry.streams.end() ? nullptr : &*found;
}

struct Located {
    const Stream* stream{nullptr};
    const Buffer* buffer{nullptr};
    const BufferView* view{nullptr};
    long long components{0};
    int comp_size{0};
    uint64_t base{0};
    uint64_t step{0};
    uint64_t element_size{0};
    uint64_t count{0};
    bool usable{false};
};

uint64_t element_address(const Located& located, uint64_t index) {
    return located.base + index * located.step;
}

bool locate(Document& doc, uint64_t data_size, const Stream& stream, const std::string& owner,
            long long components, Located& out, bool report_errors) {
    out = Located{};
    out.stream = &stream;
    if (stream.view.empty()) return false;
    out.components = components;
    out.comp_size = component_size(stream.component_type);
    out.view = find_view(doc, stream.view);
    out.buffer = out.view ? find_buffer(doc, out.view->buffer) : nullptr;
    if (!out.view || !out.buffer || components <= 0 || out.comp_size <= 0 || stream.count < 0 ||
        stream.byte_offset < 0 || out.view->byte_offset < 0 || out.view->byte_length < 1 ||
        out.view->byte_stride < 0 || out.buffer->byte_offset < 0)
        return false;

    uint64_t view_start = 0;
    uint64_t view_end = 0;
    uint64_t base = 0;
    if (!add_u64(static_cast<uint64_t>(out.buffer->byte_offset),
                 static_cast<uint64_t>(out.view->byte_offset), view_start) ||
        !add_u64(view_start, static_cast<uint64_t>(out.view->byte_length), view_end) ||
        !add_u64(view_start, static_cast<uint64_t>(stream.byte_offset), base)) {
        if (report_errors)
            report(doc, stream.line, "<" + stream.name + "> of " + owner +
                                         " offset arithmetic overflows (BINARY.md §3)");
        return false;
    }
    uint64_t element_size = 0;
    if (!mul_u64(static_cast<uint64_t>(components), static_cast<uint64_t>(out.comp_size), element_size))
        return false;
    const uint64_t step = out.view->byte_stride > 0
                              ? static_cast<uint64_t>(out.view->byte_stride)
                              : element_size;
    const uint64_t count = static_cast<uint64_t>(stream.count);
    uint64_t last = 0;
    uint64_t span_end = 0;
    if (count > 0 && (!mul_u64(count - 1, step, last) ||
                      !add_u64(static_cast<uint64_t>(stream.byte_offset), last, last) ||
                      !add_u64(last, element_size, span_end))) {
        if (report_errors)
            report(doc, stream.line, "<" + stream.name + "> of " + owner +
                                         " span arithmetic overflows (BINARY.md §3)");
        return false;
    }
    if (count > 0 && span_end > static_cast<uint64_t>(out.view->byte_length)) {
        if (report_errors)
            report(doc, stream.line, "<" + stream.name + "> of " + owner +
                                         " extends past the end of bufferView '" + out.view->id +
                                         "' (BINARY.md §7)");
        return false;
    }
    if (view_end > data_size || base > data_size ||
        (count > 0 && (span_end > data_size - view_start || span_end > data_size - base))) {
        if (report_errors)
            report(doc, stream.line, "<" + stream.name + "> of " + owner +
                                         " addresses bytes outside the pool (BINARY.md §3)");
        return false;
    }
    out.base = base;
    out.step = step;
    out.element_size = element_size;
    out.count = count;
    out.usable = true;
    return true;
}

void collect_ref(Document& doc, uint64_t data_size, const Stream& stream, std::vector<Located>& refs) {
    Located located;
    if (!locate(doc, data_size, stream, "", fixed_components(stream.name), located, false)) {
        // Keep unusable/unknown streams in the list so their view is conservatively skipped by
        // the padding scan rather than mistaken for padding.
        located = Located{};
        located.stream = &stream;
        located.view = find_view(doc, stream.view);
    }
    refs.push_back(located);
}

bool three_numbers(const std::vector<NamedValue>& values, const std::string& key, double out[3]) {
    const auto found = std::find_if(values.begin(), values.end(),
                                    [&](const NamedValue& v) { return v.key == key; });
    if (found == values.end()) return false;
    int index = 0;
    std::size_t i = 0;
    while (i < found->text.size() && index < 3) {
        while (i < found->text.size() &&
               std::isspace(static_cast<unsigned char>(found->text[i])))
            ++i;
        const auto begin = i;
        while (i < found->text.size() &&
               !std::isspace(static_cast<unsigned char>(found->text[i])))
            ++i;
        if (begin == i) break;
        if (!number_text(std::string_view(found->text).substr(begin, i - begin), out[index]))
            return false;
        ++index;
    }
    return index == 3;
}

void check_positions(Document& doc, const std::vector<uint8_t>& data, const Located& located,
                     const std::string& owner) {
    if (located.count == 0) return;
    const auto& stream = *located.stream;
    if (stream.component_type == "float32") {
        for (uint64_t i = 0; i < located.count; ++i) {
            const uint64_t address = element_address(located, i);
            for (int c = 0; c < 3; ++c) {
                if (!std::isfinite(read_f32(data, address + static_cast<uint64_t>(c) * 4))) {
                    report(doc, stream.line, "positions[" + std::to_string(i) + "] of " + owner +
                                                 " is not finite (BINARY.md §6)");
                    return;
                }
            }
        }
        return;
    }
    double offset[3], scale[3], minimum[3], maximum[3];
    if (!three_numbers(stream.quantization, "offset", offset) ||
        !three_numbers(stream.quantization, "scale", scale) ||
        !three_numbers(stream.quantization, "min", minimum) ||
        !three_numbers(stream.quantization, "max", maximum))
        return;
    for (uint64_t i = 0; i < located.count; ++i) {
        const uint64_t address = element_address(located, i);
        for (int c = 0; c < 3; ++c) {
            const double q = static_cast<double>(read_u16(data, address + static_cast<uint64_t>(c) * 2));
            const double decoded = offset[c] + (q / 65535.0) * scale[c];
            const double tolerance =
                kQuantizationTolerance *
                std::max({std::fabs(minimum[c]), std::fabs(maximum[c]), 1.0});
            if (!std::isfinite(decoded) || decoded < minimum[c] - tolerance ||
                decoded > maximum[c] + tolerance) {
                report(doc, stream.line, "quantized positions[" + std::to_string(i) + "] of " + owner +
                                             " decodes outside its declared [min,max] (BINARY.md §6)");
                return;
            }
        }
    }
}

bool signed_minimum(const std::string& type, long long raw) {
    return (type == "int8" && raw == -128) || (type == "int16" && raw == -32768);
}

double decode_component(const std::vector<uint8_t>& data, uint64_t address, const Stream& stream,
                        bool& bad) {
    if (stream.component_type == "float32") return read_f32(data, address);
    long long raw = 0;
    int bits = 0;
    if (stream.component_type == "uint8") {
        raw = data[address];
        bits = 8;
    } else if (stream.component_type == "int8") {
        raw = read_i8(data, address);
        bits = 8;
    } else if (stream.component_type == "uint16") {
        raw = read_u16(data, address);
        bits = 16;
    } else if (stream.component_type == "int16") {
        raw = read_i16(data, address);
        bits = 16;
    } else if (stream.component_type == "uint32") {
        raw = read_u32(data, address);
        bits = 32;
    }
    if (!stream.normalized) return static_cast<double>(raw);
    if (stream.component_type == "int8" || stream.component_type == "int16") {
        if (signed_minimum(stream.component_type, raw)) {
            bad = true;
            return 0;
        }
        const double positive = static_cast<double>((1LL << (bits - 1)) - 1);
        return std::max(static_cast<double>(raw) / positive, -1.0);
    }
    if (bits == 32) return static_cast<double>(raw) / 4294967295.0;
    return static_cast<double>(raw) / static_cast<double>((1LL << bits) - 1);
}

long long read_integer(const std::vector<uint8_t>& data, uint64_t address,
                       const std::string& type) {
    if (type == "uint8") return data[address];
    if (type == "int8") return read_i8(data, address);
    if (type == "uint16") return read_u16(data, address);
    if (type == "int16") return read_i16(data, address);
    if (type == "uint32") return read_u32(data, address);
    return 0;
}

void check_normals(Document& doc, const std::vector<uint8_t>& data, const Located& located,
                   const std::string& owner) {
    const auto& stream = *located.stream;
    for (uint64_t i = 0; i < located.count; ++i) {
        const uint64_t address = element_address(located, i);
        double normal[3]{};
        bool bad = false;
        for (int c = 0; c < 3; ++c) {
            const uint64_t at = address + static_cast<uint64_t>(c) * located.comp_size;
            normal[c] = decode_component(data, at, stream, bad);
            if (bad) {
                report(doc, stream.line, "normals[" + std::to_string(i) + "] of " + owner +
                                             " uses the invalid signed minimum value (BINARY.md §6)");
                return;
            }
            if (!std::isfinite(normal[c])) {
                report(doc, stream.line, "normals[" + std::to_string(i) + "] of " + owner +
                                             " contains a non-finite value (BINARY.md §6)");
                return;
            }
        }
        const double length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] +
                                        normal[2] * normal[2]);
        if (!std::isfinite(length) || std::fabs(length - 1.0) > kUnitTolerance) {
            report(doc, stream.line, "normals[" + std::to_string(i) + "] of " + owner +
                                         " is not unit length (FORMAT.md §10)");
            return;
        }
    }
}

void check_tangents(Document& doc, const std::vector<uint8_t>& data, const Located& located,
                    const std::string& owner) {
    const auto& stream = *located.stream;
    for (uint64_t i = 0; i < located.count; ++i) {
        const uint64_t address = element_address(located, i);
        double w = 0;
        bool bad = false;
        for (int c = 0; c < 4; ++c) {
            const uint64_t at = address + static_cast<uint64_t>(c) * located.comp_size;
            const double value = decode_component(data, at, stream, bad);
            if (bad) {
                report(doc, stream.line, "tangents[" + std::to_string(i) + "] of " + owner +
                                             " uses the invalid signed minimum value (BINARY.md §6)");
                return;
            }
            if (!std::isfinite(value)) {
                report(doc, stream.line, "tangents[" + std::to_string(i) + "] of " + owner +
                                             " contains a non-finite value (BINARY.md §6)");
                return;
            }
            if (c == 3) w = value;
        }
        if (w != 1.0 && w != -1.0) {
            report(doc, stream.line, "tangents[" + std::to_string(i) + "].w of " + owner +
                                         " must be exactly -1 or +1 (FORMAT.md §10)");
            return;
        }
    }
}

void check_uv(Document& doc, const std::vector<uint8_t>& data, const Located& located,
              const std::string& owner) {
    const auto& stream = *located.stream;
    if (stream.component_type != "float32") return;
    for (uint64_t i = 0; i < located.count; ++i) {
        const uint64_t address = element_address(located, i);
        for (int c = 0; c < 2; ++c) {
            if (!std::isfinite(read_f32(data, address + static_cast<uint64_t>(c) * 4))) {
                report(doc, stream.line, stream.name + "[" + std::to_string(i) + "] of " + owner +
                                             " contains a non-finite value (BINARY.md §6)");
                return;
            }
        }
    }
}

void check_indices(Document& doc, const std::vector<uint8_t>& data, const Located& located,
                   const Stream* positions, const std::string& owner) {
    if (!positions || positions->count < 0) return;
    const auto& stream = *located.stream;
    for (uint64_t i = 0; i < located.count; ++i) {
        const uint64_t address = element_address(located, i);
        uint64_t index = 0;
        if (stream.component_type == "uint16")
            index = read_u16(data, address);
        else if (stream.component_type == "uint32")
            index = read_u32(data, address);
        else
            return;
        if (index >= static_cast<uint64_t>(positions->count)) {
            report(doc, stream.line, "indices[" + std::to_string(i) + "]=" + std::to_string(index) +
                                         " of " + owner + " is outside [0, positions.count=" +
                                         std::to_string(positions->count) + ") (FORMAT.md §10)");
            return;
        }
    }
}

void check_weights(Document& doc, const std::vector<uint8_t>& data, const Located& weights,
                   const Located* joints, const std::string& owner) {
    if (weights.stream->component_type != "uint16") return;
    for (uint64_t i = 0; i < weights.count; ++i) {
        const uint64_t address = element_address(weights, i);
        double sum = 0;
        long long raw[4]{};
        for (int c = 0; c < 4; ++c) {
            raw[c] = read_u16(data, address + static_cast<uint64_t>(c) * 2);
            sum += static_cast<double>(raw[c]) / 65535.0;
        }
        if (!std::isfinite(sum) || std::fabs(sum - 1.0) > kWeightTolerance) {
            report(doc, weights.stream->line, "weights0[" + std::to_string(i) + "] of " + owner +
                                                  " sums to " + std::to_string(sum) +
                                                  ", not 1.0 within 1e-4 (FORMAT.md §9)");
            return;
        }
        bool zero_seen = false;
        int last_active = -1;
        for (int c = 0; c < 4; ++c) {
            if (raw[c] == 0) {
                zero_seen = true;
            } else {
                if (zero_seen) {
                    report(doc, weights.stream->line, "weights0[" + std::to_string(i) + "] of " + owner +
                                                          " has a non-zero influence after a zero weight (FORMAT.md §9)");
                    return;
                }
                last_active = c;
            }
        }
        if (joints && joints->usable && last_active >= 0 && last_active < 3) {
            const uint64_t joint_address = element_address(*joints, i);
            const long long repeated = read_integer(data,
                                                    joint_address +
                                                        static_cast<uint64_t>(last_active) *
                                                            joints->comp_size,
                                                    joints->stream->component_type);
            for (int c = last_active + 1; c < 4; ++c) {
                const long long value = read_integer(data,
                                                     joint_address +
                                                         static_cast<uint64_t>(c) * joints->comp_size,
                                                     joints->stream->component_type);
                if (value != repeated) {
                    report(doc, weights.stream->line, "weights0[" + std::to_string(i) + "] of " + owner +
                                                          " repeats joint " + std::to_string(value) +
                                                          " after the last non-zero influence, expected " +
                                                          std::to_string(repeated) + " (FORMAT.md §9)");
                    return;
                }
            }
        }
    }
}

void check_joint_range(Document& doc, const std::vector<uint8_t>& data, const Document& const_doc,
                       const Primitive& primitive) {
    if (primitive.skin.empty()) return;
    const auto* geometry = find_geometry(const_doc, primitive.geometry);
    const auto* skin = find_skin(const_doc, primitive.skin);
    const auto* stream = geometry ? find_stream(*geometry, "joints0") : nullptr;
    if (!geometry || !skin || !stream || stream->view.empty()) return;
    const auto* skeleton = find_skeleton(const_doc, skin->skeleton);
    if (!skeleton) return;
    const auto joint_count = static_cast<uint64_t>(skeleton->joints.size());
    Located joints;
    if (!locate(doc, static_cast<uint64_t>(data.size()), *stream,
                "geometry id=\"" + geometry->id + "\"", 4, joints, true))
        return;
    for (uint64_t i = 0; i < joints.count; ++i) {
        const uint64_t address = element_address(joints, i);
        for (int c = 0; c < 4; ++c) {
            const long long index = read_integer(data,
                                                 address + static_cast<uint64_t>(c) * joints.comp_size,
                                                 stream->component_type);
            if (index < 0 || static_cast<uint64_t>(index) >= joint_count) {
                report(doc, stream->line, "joints0[" + std::to_string(i) + "][" +
                                              std::to_string(c) + "]=" + std::to_string(index) +
                                              " of geometry id=\"" + geometry->id +
                                              "\" must be below the " + std::to_string(joint_count) +
                                              " joints of skeleton id=\"" + skeleton->id +
                                              "\" (FORMAT.md §9)");
                return;
            }
        }
    }
}

void check_geometry_bytes(Document& doc, const std::vector<uint8_t>& data,
                          const Geometry& geometry) {
    const std::string owner = "geometry id=\"" + geometry.id + "\"";
    const auto* positions = find_stream(geometry, "positions");
    const auto* joints = find_stream(geometry, "joints0");
    Located joints_located;
    bool has_joints = false;
    if (joints && !joints->view.empty())
        has_joints = locate(doc, static_cast<uint64_t>(data.size()), *joints, owner, 4,
                            joints_located, true);

    for (const auto& stream : geometry.streams) {
        if (stream.view.empty()) continue;
        const long long components = fixed_components(stream.name);
        if (components <= 0) continue; // colors0: component count is 3 or 4
        Located located;
        if (!locate(doc, static_cast<uint64_t>(data.size()), stream, owner, components, located, true))
            continue;
        if (stream.name == "positions") {
            check_positions(doc, data, located, owner);
        } else if (stream.name == "normals") {
            check_normals(doc, data, located, owner);
        } else if (stream.name == "tangents") {
            check_tangents(doc, data, located, owner);
        } else if (stream.name == "uv0" || stream.name == "uv1") {
            check_uv(doc, data, located, owner);
        } else if (stream.name == "indices") {
            check_indices(doc, data, located, positions, owner);
        } else if (stream.name == "weights0") {
            check_weights(doc, data, located, has_joints ? &joints_located : nullptr, owner);
        }
    }

    for (const auto& stream : geometry.morph_streams) {
        if (stream.view.empty()) continue;
        Located located;
        if (!locate(doc, static_cast<uint64_t>(data.size()), stream, owner, 3, located, true))
            continue;
        if (stream.name == "targetPositions" || stream.component_type == "float32") {
            for (uint64_t i = 0; i < located.count; ++i) {
                const uint64_t address = element_address(located, i);
                for (int c = 0; c < 3; ++c) {
                    if (!std::isfinite(read_f32(data, address + static_cast<uint64_t>(c) * 4))) {
                        report(doc, stream.line, stream.name + "[" + std::to_string(i) + "] of " +
                                                     owner + " contains a non-finite value (BINARY.md §6)");
                        return;
                    }
                }
            }
        } else {
            for (uint64_t i = 0; i < located.count; ++i) {
                const uint64_t address = element_address(located, i);
                for (int c = 0; c < 3; ++c) {
                    const uint64_t at = address + static_cast<uint64_t>(c) * located.comp_size;
                    if (stream.normalized &&
                        signed_minimum(stream.component_type, read_integer(data, at, stream.component_type))) {
                        report(doc, stream.line, stream.name + "[" + std::to_string(i) + "] of " +
                                                     owner + " uses the invalid signed minimum value (BINARY.md §6)");
                        return;
                    }
                }
            }
        }
    }
}

bool covered_at(const Located& located, uint64_t pool_offset) {
    if (!located.usable || located.count == 0 || located.step == 0) return false;
    if (pool_offset < located.base) return false;
    const uint64_t relative = pool_offset - located.base;
    const uint64_t index = relative / located.step;
    if (index >= located.count) return false;
    return (relative % located.step) < located.element_size;
}

void check_padding(Document& doc, const std::vector<uint8_t>& data,
                   const std::vector<Located>& refs) {
    for (const auto& view : doc.views) {
        const auto* buffer = find_buffer(doc, view.buffer);
        if (!buffer || buffer->byte_offset < 0 || view.byte_offset < 0 || view.byte_length < 1) continue;
        uint64_t start = 0, end = 0;
        if (!add_u64(static_cast<uint64_t>(buffer->byte_offset),
                     static_cast<uint64_t>(view.byte_offset), start) ||
            !add_u64(start, static_cast<uint64_t>(view.byte_length), end) ||
            end > static_cast<uint64_t>(data.size()))
            continue;
        std::vector<const Located*> view_refs;
        bool ambiguous = false;
        for (const auto& ref : refs) {
            if (ref.view != &view) continue;
            if (!ref.usable) ambiguous = true;
            else view_refs.push_back(&ref);
        }
        if (ambiguous) continue;
        for (uint64_t offset = start; offset < end; ++offset) {
            bool covered = false;
            for (const auto* ref : view_refs)
                if (covered_at(*ref, offset)) { covered = true; break; }
            if (!covered && data[offset] != 0) {
                report(doc, view.line, "bufferView id=\"" + view.id +
                                           "\" contains non-zero padding at pool byte " +
                                           std::to_string(offset) + " (BINARY.md §4)");
                break;
            }
        }
    }

    std::vector<std::pair<uint64_t, uint64_t>> intervals;
    for (const auto& view : doc.views) {
        const auto* buffer = find_buffer(doc, view.buffer);
        if (!buffer || buffer->byte_offset < 0 || view.byte_offset < 0 || view.byte_length < 1) continue;
        uint64_t start = 0, end = 0;
        if (!add_u64(static_cast<uint64_t>(buffer->byte_offset),
                     static_cast<uint64_t>(view.byte_offset), start) ||
            !add_u64(start, static_cast<uint64_t>(view.byte_length), end) ||
            end > static_cast<uint64_t>(data.size()))
            continue;
        intervals.emplace_back(start, end);
    }
    std::sort(intervals.begin(), intervals.end());
    uint64_t cursor = 0;
    for (const auto& [start, end] : intervals) {
        if (start > cursor) {
            for (uint64_t offset = cursor; offset < start; ++offset) {
                if (data[offset] != 0) {
                    report(doc, doc.pool.line, "pool has non-zero padding at byte " +
                                                   std::to_string(offset) +
                                                   " outside any bufferView (BINARY.md §4)");
                    return;
                }
            }
        }
        cursor = std::max(cursor, end);
    }
    for (uint64_t offset = cursor; offset < data.size(); ++offset) {
        if (data[offset] != 0) {
            report(doc, doc.pool.line, "pool has non-zero padding at byte " +
                                           std::to_string(offset) +
                                           " outside any bufferView (BINARY.md §4)");
            return;
        }
    }
}

} // namespace

void validate_pool_data(Document& doc, const std::vector<uint8_t>& data) {
    if (!doc.pool.present || doc.pool.byte_length < 0) return;
    const auto expected = static_cast<uint64_t>(doc.pool.byte_length);
    if (data.size() != expected) {
        report(doc, doc.pool.line, "pool is " + std::to_string(data.size()) +
                                       " bytes but pool/@byteLength is " +
                                       std::to_string(expected) + " (BINARY.md §2)");
        return;
    }

    for (const auto& buffer : doc.buffers) {
        if (buffer.byte_offset < 0 || buffer.byte_length < 1) continue;
        const uint64_t offset = static_cast<uint64_t>(buffer.byte_offset);
        const uint64_t length = static_cast<uint64_t>(buffer.byte_length);
        if (offset > data.size() || length > data.size() - offset) {
            report(doc, buffer.line, "buffer id=\"" + buffer.id + "\" range [" +
                                         std::to_string(offset) + ", " +
                                         std::to_string(offset + length) +
                                         ") lies outside the pool's " +
                                         std::to_string(data.size()) + " bytes (BINARY.md §3)");
            return;
        }
    }

    std::vector<Located> refs;
    for (const auto& geometry : doc.geometries) {
        for (const auto& stream : geometry.streams)
            if (!stream.view.empty())
                collect_ref(doc, static_cast<uint64_t>(data.size()), stream, refs);
        for (const auto& stream : geometry.morph_streams)
            if (!stream.view.empty())
                collect_ref(doc, static_cast<uint64_t>(data.size()), stream, refs);
        check_geometry_bytes(doc, data, geometry);
    }
    for (const auto& skeleton : doc.skeletons) {
        if (!skeleton.has_inverse_bind) continue;
        const auto& stream = skeleton.inverse_bind;
        if (stream.view.empty()) continue;
        collect_ref(doc, static_cast<uint64_t>(data.size()), stream, refs);
        Located located;
        const std::string owner = "skeleton id=\"" + skeleton.id + "\"";
        if (!locate(doc, static_cast<uint64_t>(data.size()), stream, owner, 16, located, true))
            continue;
        if (stream.component_type != "float32") continue;
        for (uint64_t i = 0; i < located.count; ++i) {
            const uint64_t address = element_address(located, i);
            for (int c = 0; c < 16; ++c) {
                if (!std::isfinite(read_f32(data, address + static_cast<uint64_t>(c) * 4))) {
                    report(doc, stream.line, "inverseBindMatrices[" + std::to_string(i) +
                                                 "] of " + owner + " contains a non-finite value (BINARY.md §6)");
                    return;
                }
            }
        }
    }
    for (const auto& animation : doc.animations) {
        for (const auto& sampler : animation.samplers) {
            if (sampler.has_input && !sampler.input.view.empty())
                collect_ref(doc, static_cast<uint64_t>(data.size()), sampler.input, refs);
            if (sampler.has_output && !sampler.output.view.empty())
                collect_ref(doc, static_cast<uint64_t>(data.size()), sampler.output, refs);
        }
    }
    auto property_components = [&](const Animation& animation, const Sampler& sampler) -> long long {
        long long expected = -1;
        bool first = true;
        for (const auto& channel : animation.channels) {
            if (channel.sampler != sampler.id) continue;
            long long comp = 0;
            if (channel.property == "translation" || channel.property == "scale") comp = 3;
            else if (channel.property == "rotation") comp = 4;
            else if (channel.property == "morphWeights") {
                const auto found = std::find_if(doc.primitives.begin(), doc.primitives.end(),
                                                [&](const Primitive& p) { return p.id == channel.target; });
                if (found != doc.primitives.end()) {
                    const auto* geometry = find_geometry(doc, found->geometry);
                    if (geometry && geometry->has_morph) comp = geometry->morph_count;
                }
                if (comp <= 0) comp = -1;
            }
            if (comp <= 0) continue;
            if (first) { expected = comp; first = false; }
            else if (expected != comp) { expected = -2; break; }
        }
        return expected;
    };

    for (const auto& animation : doc.animations) {
        const std::string aowner = "animation id=\"" + animation.id + "\"";
        for (const auto& sampler : animation.samplers) {
            const std::string of = "sampler id=\"" + sampler.id + "\"";
            if (sampler.has_input && !sampler.input.view.empty()) {
                Located located;
                if (locate(doc, static_cast<uint64_t>(data.size()), sampler.input, of, 1, located, true)) {
                    double previous = -1;
                    bool have_previous = false;
                    for (uint64_t i = 0; i < located.count; ++i) {
                        const uint64_t address = element_address(located, i);
                        const double t = read_f32(data, address);
                        if (!std::isfinite(t)) {
                            report(doc, sampler.input.line, "input[" + std::to_string(i) + "] of " + of + " is not finite");
                            break;
                        }
                        if (t < 0 || (animation.has_duration && t > animation.duration)) {
                            report(doc, sampler.input.line, "input[" + std::to_string(i) + "] of " + of +
                                                             " is outside [0, duration]");
                            break;
                        }
                        if (have_previous && !(t > previous)) {
                            report(doc, sampler.input.line, "input[" + std::to_string(i) + "] of " + of +
                                                             " is not strictly increasing");
                            break;
                        }
                        previous = t;
                        have_previous = true;
                    }
                }
            }
            if (sampler.has_output && !sampler.output.view.empty()) {
                const long long comp = property_components(animation, sampler);
                if (comp > 0) {
                    Located located;
                    if (locate(doc, static_cast<uint64_t>(data.size()), sampler.output, of, static_cast<int>(comp), located, true)) {
                        for (uint64_t i = 0; i < located.count; ++i) {
                            const uint64_t address = element_address(located, i);
                            for (int c = 0; c < comp; ++c) {
                                if (!std::isfinite(read_f32(data, address + static_cast<uint64_t>(c) * located.comp_size))) {
                                    report(doc, sampler.output.line, "output[" + std::to_string(i) + "] of " + of +
                                                                     " contains a non-finite value");
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    for (const auto& primitive : doc.primitives) check_joint_range(doc, data, doc, primitive);
    check_padding(doc, data, refs);
}

void validate_pool_bytes(Document& doc) {
    if (!doc.pool.present) return;
    if (doc.pool.byte_length < 0 || doc.pool.src.empty()) return;

    std::string reason;
    if (!safe_relative_path(doc.pool.src, reason)) {
        report(doc, doc.pool.line, "<pool> src '" + doc.pool.src +
                                       "' violates the path policy: " + reason + " (FORMAT.md §5)");
        return;
    }
    const auto pool_path = doc.source_path.parent_path() / doc.pool.src;
    std::error_code error;
    const auto actual_size = std::filesystem::file_size(pool_path, error);
    if (error) {
        report(doc, doc.pool.line, "cannot open pool file '" + pool_path.string() + "': " + error.message());
        return;
    }
    const auto expected = static_cast<uint64_t>(doc.pool.byte_length);
    if (static_cast<uint64_t>(actual_size) != expected) {
        report(doc, doc.pool.line, "pool file '" + pool_path.string() + "' is " +
                                       std::to_string(actual_size) + " bytes but pool/@byteLength is " +
                                       std::to_string(expected) + " (BINARY.md §2)");
        return;
    }
    if (expected > static_cast<uint64_t>(std::numeric_limits<std::size_t>::max())) {
        report(doc, doc.pool.line, "pool length does not fit this reader's address space (BINARY.md §3)");
        return;
    }
    std::ifstream file(pool_path, std::ios::binary);
    if (!file) {
        report(doc, doc.pool.line, "cannot open pool file '" + pool_path.string() + "'");
        return;
    }
    std::vector<uint8_t> data(static_cast<std::size_t>(expected));
    if (expected > 0) {
        file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(expected));
        if (!file || static_cast<uint64_t>(file.gcount()) != expected) {
            report(doc, doc.pool.line, "cannot read all " + std::to_string(expected) +
                                           " bytes from pool file '" + pool_path.string() + "'");
            return;
        }
    }

    validate_pool_data(doc, data);
}

} // namespace g3d
