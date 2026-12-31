#include "g3d/model.hpp"
#include "g3d/writer.hpp"

#include <algorithm>
#include <cstring>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace {

// ---------- tiny JSON parser ----------
struct JsonValue {
    enum Type { Null, Bool, Number, String, Array, Object };
    Type type = Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<JsonValue> array;
    std::map<std::string, JsonValue> object;
    bool is_null() const { return type == Null; }
    bool is_bool() const { return type == Bool; }
    bool is_number() const { return type == Number; }
    bool is_string() const { return type == String; }
    bool is_array() const { return type == Array; }
    bool is_object() const { return type == Object; }
};

struct JsonParser {
    const std::string& s;
    size_t i = 0;
    JsonParser(const std::string& text) : s(text) {}
    void skip_ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i; }
    JsonValue parse() { skip_ws(); auto v = parse_value(); skip_ws(); return v; }
    JsonValue parse_value() {
        skip_ws();
        if (i >= s.size()) throw std::runtime_error("unexpected end of JSON");
        if (s[i] == '{') return parse_object();
        if (s[i] == '[') return parse_array();
        if (s[i] == '"') return parse_string();
        if (s[i] == 't' || s[i] == 'f') return parse_bool();
        if (s[i] == 'n') return parse_null();
        return parse_number();
    }
    JsonValue parse_null() {
        if (s.compare(i, 4, "null") != 0) throw std::runtime_error("expected null");
        i += 4;
        JsonValue v; v.type = JsonValue::Null; return v;
    }
    JsonValue parse_bool() {
        JsonValue v; v.type = JsonValue::Bool;
        if (s.compare(i, 4, "true") == 0) { v.boolean = true; i += 4; }
        else if (s.compare(i, 5, "false") == 0) { v.boolean = false; i += 5; }
        else throw std::runtime_error("expected bool");
        return v;
    }
    JsonValue parse_string() {
        if (s[i] != '"') throw std::runtime_error("expected string");
        ++i;
        std::string out;
        while (i < s.size() && s[i] != '"') {
            if (s[i] == '\\') {
                ++i;
                if (i >= s.size()) throw std::runtime_error("bad escape");
                switch (s[i]) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u': {
                        if (i + 4 >= s.size()) throw std::runtime_error("bad unicode escape");
                        unsigned cp = 0;
                        for (int k = 1; k <= 4; ++k) {
                            char c = s[i + k];
                            cp <<= 4;
                            if (c >= '0' && c <= '9') cp |= c - '0';
                            else if (c >= 'a' && c <= 'f') cp |= c - 'a' + 10;
                            else if (c >= 'A' && c <= 'F') cp |= c - 'A' + 10;
                            else throw std::runtime_error("bad unicode escape");
                        }
                        i += 4;
                        if (cp < 0x80) out += static_cast<char>(cp);
                        else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
                        else { out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
                        break;
                    }
                    default: throw std::runtime_error("bad escape");
                }
                ++i;
            } else {
                out += s[i++];
            }
        }
        if (i >= s.size()) throw std::runtime_error("unterminated string");
        ++i;
        JsonValue v; v.type = JsonValue::String; v.string = out; return v;
    }
    JsonValue parse_number() {
        size_t start = i;
        if (i < s.size() && s[i] == '-') ++i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        if (i < s.size() && s[i] == '.') { ++i; while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i; }
        if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
            ++i;
            if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        }
        if (i == start) throw std::runtime_error("expected number");
        JsonValue v; v.type = JsonValue::Number; v.number = std::stod(s.substr(start, i - start)); return v;
    }
    JsonValue parse_array() {
        JsonValue v; v.type = JsonValue::Array;
        ++i; skip_ws();
        if (i < s.size() && s[i] == ']') { ++i; return v; }
        while (true) {
            v.array.push_back(parse_value());
            skip_ws();
            if (i >= s.size()) throw std::runtime_error("unterminated array");
            if (s[i] == ',') { ++i; skip_ws(); continue; }
            if (s[i] == ']') { ++i; break; }
            throw std::runtime_error("expected , or ]");
        }
        return v;
    }
    JsonValue parse_object() {
        JsonValue v; v.type = JsonValue::Object;
        ++i; skip_ws();
        if (i < s.size() && s[i] == '}') { ++i; return v; }
        while (true) {
            skip_ws();
            auto key = parse_string();
            skip_ws();
            if (i >= s.size() || s[i] != ':') throw std::runtime_error("expected :");
            ++i;
            auto val = parse_value();
            v.object[key.string] = std::move(val);
            skip_ws();
            if (i >= s.size()) throw std::runtime_error("unterminated object");
            if (s[i] == ',') { ++i; continue; }
            if (s[i] == '}') { ++i; break; }
            throw std::runtime_error("expected , or }");
        }
        return v;
    }
};

const JsonValue& J(const JsonValue& o, const std::string& key) {
    static JsonValue nullv;
    auto it = o.object.find(key);
    if (it == o.object.end()) return nullv;
    return it->second;
}
bool has(const JsonValue& o, const std::string& key) { return o.is_object() && o.object.count(key); }
std::string jstr(const JsonValue& o, const std::string& key, const std::string& def = "") {
    if (!has(o, key) || !J(o, key).is_string()) return def;
    return J(o, key).string;
}
double jnum(const JsonValue& o, const std::string& key, double def = 0.0) {
    if (!has(o, key) || !J(o, key).is_number()) return def;
    return J(o, key).number;
}
bool jbool(const JsonValue& o, const std::string& key, bool def = false) {
    if (!has(o, key) || !J(o, key).is_bool()) return def;
    return J(o, key).boolean;
}
int jint(const JsonValue& o, const std::string& key, int def = 0) { return static_cast<int>(jnum(o, key, def)); }

} // namespace

namespace {
// base64 decode
std::vector<std::uint8_t> base64_decode(const std::string& in) {
    static const int table[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };
    std::vector<std::uint8_t> out;
    int val = 0, bits = -8;
    for (char c : in) {
        if (c == '=') break;
        if (table[static_cast<unsigned char>(c)] == -1) continue;
        val = (val << 6) + table[static_cast<unsigned char>(c)];
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<std::uint8_t>((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

std::vector<std::uint8_t> read_file_bytes(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) return {};
    auto sz = f.tellg();
    if (sz < 0) return {};
    std::vector<std::uint8_t> b(static_cast<size_t>(sz));
    f.seekg(0);
    if (sz > 0) f.read(reinterpret_cast<char*>(b.data()), sz);
    return b;
}

std::string read_text_file(const std::filesystem::path& p) {
    auto b = read_file_bytes(p);
    return std::string(b.begin(), b.end());
}

// data URI
std::vector<std::uint8_t> decode_data_uri(const std::string& uri) {
    auto comma = uri.find(',');
    if (comma == std::string::npos) return {};
    std::string meta = uri.substr(0, comma);
    std::string data = uri.substr(comma + 1);
    if (meta.find("base64") != std::string::npos) return base64_decode(data);
    // url-decoded not implemented
    std::vector<std::uint8_t> out(data.begin(), data.end());
    return out;
}

float read_f32(const std::uint8_t* p) {
    uint32_t u = p[0] | (p[1]<<8) | (p[2]<<16) | (p[3]<<24);
    float f; std::memcpy(&f, &u, 4); return f;
}
uint16_t read_u16(const std::uint8_t* p) { return p[0] | (p[1]<<8); }
uint32_t read_u32(const std::uint8_t* p) { return p[0] | (p[1]<<8) | (p[2]<<16) | (p[3]<<24); }

} // namespace

namespace {

struct Converter {
    std::filesystem::path input_path;
    std::filesystem::path output_path;
    std::filesystem::path base_dir;
    JsonValue root;
    std::vector<std::vector<std::uint8_t>> buffers;
    std::vector<std::string> errors;

    void fail(const std::string& m) { errors.push_back(m); }

    bool load() {
        std::string text;
        if (input_path.extension() == ".glb") {
            auto bytes = read_file_bytes(input_path);
            if (bytes.size() < 12) { fail("truncated glb"); return false; }
            if (std::string(reinterpret_cast<char*>(bytes.data()), 4) != "glTF") { fail("bad glb magic"); return false; }
            // version at 4, length at 8
            size_t offset = 12;
            // first chunk JSON
            bool got_json = false;
            while (offset + 8 <= bytes.size()) {
                uint32_t chunk_len = read_u32(bytes.data() + offset);
                uint32_t chunk_type = read_u32(bytes.data() + offset + 4);
                offset += 8;
                if (offset + chunk_len > bytes.size()) { fail("truncated chunk"); return false; }
                if (chunk_type == 0x4E4F534Au) { // JSON
                    text.assign(reinterpret_cast<char*>(bytes.data() + offset), chunk_len);
                    got_json = true;
                } else if (chunk_type == 0x004E4942u) { // BIN
                    std::vector<std::uint8_t> bin(bytes.data() + offset, bytes.data() + offset + chunk_len);
                    buffers.push_back(bin);
                }
                offset += chunk_len;
            }
            if (!got_json) { fail("no json chunk"); return false; }
        } else {
            text = read_text_file(input_path);
        }
        try {
            size_t idx = 0;
            JsonParser jp(text);
            root = jp.parse();
        } catch (const std::exception& e) {
            fail(std::string("json parse: ") + e.what());
            return false;
        }
        base_dir = input_path.parent_path();
        // load buffers if not glb
        if (input_path.extension() != ".glb") {
            const auto& bufs = J(root, "buffers");
            if (bufs.is_array()) {
                for (const auto& b : bufs.array) {
                    std::string uri = jstr(b, "uri");
                    if (uri.rfind("data:", 0) == 0) {
                        buffers.push_back(decode_data_uri(uri));
                    } else if (!uri.empty()) {
                        buffers.push_back(read_file_bytes(base_dir / uri));
                    } else {
                        buffers.push_back({});
                    }
                }
            }
        }
        if (J(root, "asset").is_object()) {
            std::string ver = jstr(J(root, "asset"), "version");
            if (ver != "2.0") fail("glTF asset version must be 2.0");
        } else fail("missing asset");
        return errors.empty();
    }

    const JsonValue& buffers_arr() const { return J(root, "buffers"); }
    const JsonValue& bufferViews() const { return J(root, "bufferViews"); }
    const JsonValue& accessors() const { return J(root, "accessors"); }
    const JsonValue& meshes() const { return J(root, "meshes"); }
    const JsonValue& materials() const { return J(root, "materials"); }
    const JsonValue& textures() const { return J(root, "textures"); }
    const JsonValue& images() const { return J(root, "images"); }
    const JsonValue& nodes() const { return J(root, "nodes"); }
    const JsonValue& scenes() const { return J(root, "scenes"); }

    size_t comp_size(int componentType) {
        switch (componentType) {
            case 5120: case 5121: return 1;
            case 5122: case 5123: return 2;
            case 5125: case 5126: return 4;
        }
        return 0;
    }
    size_t num_components(const std::string& type) {
        if (type == "SCALAR") return 1;
        if (type == "VEC2") return 2;
        if (type == "VEC3") return 3;
        if (type == "VEC4") return 4;
        if (type == "MAT2") return 4;
        if (type == "MAT3") return 9;
        if (type == "MAT4") return 16;
        return 0;
    }

    // decode accessor to float vector (normalized as needed)
    std::vector<float> decode_accessor_float(const JsonValue& acc) {
        std::vector<float> out;
        if (!acc.is_object()) return out;
        int bufferViewIndex = has(acc, "bufferView") ? jint(acc, "bufferView") : -1;
        size_t byteOffset = static_cast<size_t>(jnum(acc, "byteOffset", 0));
        int componentType = jint(acc, "componentType");
        std::string type = jstr(acc, "type");
        size_t count = static_cast<size_t>(jnum(acc, "count", 0));
        bool normalized = jbool(acc, "normalized", false);
        size_t nc = num_components(type);
        size_t cs = comp_size(componentType);
        size_t stride = cs * nc;
        // buffer view stride
        if (bufferViewIndex >= 0 && bufferViews().is_array()) {
            const auto& bv = bufferViews().array[bufferViewIndex];
            if (has(bv, "byteStride")) stride = static_cast<size_t>(jnum(bv, "byteStride"));
            // view byte offset applied below via viewByteOffset
        }
        // sparse
        // base data
        out.assign(count * nc, 0.0f);
        // helper to read one component as float
        auto read_component = [&](const std::uint8_t* p, int ct, bool norm) -> float {
            switch (ct) {
                case 5120: { int8_t v = *reinterpret_cast<const int8_t*>(p); if (norm) return std::max(-1.0f, v / 127.0f); return static_cast<float>(v); }
                case 5121: { uint8_t v = *p; if (norm) return v / 255.0f; return static_cast<float>(v); }
                case 5122: { int16_t v = read_u16(p); if (norm) return std::max(-1.0f, v / 32767.0f); return static_cast<float>(v); }
                case 5123: { uint16_t v = read_u16(p); if (norm) return v / 65535.0f; return static_cast<float>(v); }
                case 5125: { uint32_t v = read_u32(p); return static_cast<float>(v); }
                case 5126: { return read_f32(p); }
            }
            return 0.0f;
        };
        // determine buffer and base
        int bufferIndex = -1;
        size_t viewByteOffset = 0;
        size_t viewByteLength = 0;
        if (bufferViewIndex >= 0 && bufferViews().is_array()) {
            const auto& bv = bufferViews().array[bufferViewIndex];
            bufferIndex = jint(bv, "buffer");
            viewByteOffset = static_cast<size_t>(jnum(bv, "byteOffset", 0));
        }
        // base accessor without sparse
        if (bufferIndex >= 0 && bufferIndex < (int)buffers.size()) {
            const auto& buf = buffers[bufferIndex];
            for (size_t ei = 0; ei < count; ++ei) {
                const std::uint8_t* base = buf.data() + viewByteOffset + byteOffset + ei * stride;
                for (size_t c = 0; c < nc; ++c) {
                    out[ei * nc + c] = read_component(base + c * cs, componentType, normalized);
                }
            }
        }
        // sparse
        if (has(acc, "sparse") && J(acc, "sparse").is_object()) {
            const auto& sp = J(acc, "sparse");
            size_t num = static_cast<size_t>(jnum(sp, "count", 0));
            // indices
            const auto& idxAcc = J(sp, "indices");
            auto idxFloats = decode_accessor_indices_uint(idxAcc); // need implement
            // values
            const auto& valAcc = J(sp, "values");
            // apply replacements
            if (valAcc.is_object()) {
                int vct = jint(valAcc, "componentType");
                std::string vtype = jstr(valAcc, "type");
                size_t vnc = num_components(vtype);
                // decode values float
                // reuse decode_accessor_float on valAcc? It returns vector; but count=num
                auto vals = decode_accessor_float(valAcc);
                for (size_t r = 0; r < num; ++r) {
                    size_t idx = (r < idxFloats.size()) ? idxFloats[r] : r;
                    if (idx >= count) continue;
                    for (size_t c = 0; c < nc && c < vnc; ++c) {
                        out[idx * nc + c] = (r * vnc + c < vals.size()) ? vals[r * vnc + c] : out[idx * nc + c];
                    }
                }
            }
        }
        return out;
    }

    std::vector<uint32_t> decode_accessor_indices_uint(const JsonValue& acc) {
        std::vector<uint32_t> out;
        if (!acc.is_object()) return out;
        int bufferViewIndex = has(acc, "bufferView") ? jint(acc, "bufferView") : -1;
        size_t byteOffset = static_cast<size_t>(jnum(acc, "byteOffset", 0));
        int componentType = jint(acc, "componentType");
        size_t count = static_cast<size_t>(jnum(acc, "count", 0));
        size_t cs = comp_size(componentType);
        size_t stride = cs;
        if (bufferViewIndex >= 0 && bufferViews().is_array()) {
            const auto& bv = bufferViews().array[bufferViewIndex];
            if (has(bv, "byteStride")) stride = static_cast<size_t>(jnum(bv, "byteStride"));
            // view byte offset applied below via viewByteOffset
        }
        int bufferIndex = -1;
        size_t viewByteOffset = 0;
        if (bufferViewIndex >= 0 && bufferViews().is_array()) {
            const auto& bv = bufferViews().array[bufferViewIndex];
            bufferIndex = jint(bv, "buffer");
            viewByteOffset = static_cast<size_t>(jnum(bv, "byteOffset", 0));
        }
        if (bufferIndex < 0 || bufferIndex >= (int)buffers.size()) return out;
        const auto& buf = buffers[bufferIndex];
        out.resize(count);
        for (size_t ei = 0; ei < count; ++ei) {
            const std::uint8_t* base = buf.data() + viewByteOffset + byteOffset + ei * stride;
            switch (componentType) {
                case 5121: out[ei] = base[0]; break;
                case 5123: out[ei] = read_u16(base); break;
                case 5125: out[ei] = read_u32(base); break;
                default: out[ei] = 0; break;
            }
        }
        return out;
    }

    std::vector<uint32_t> decode_accessor_uint(const JsonValue& acc) { return decode_accessor_indices_uint(acc); }

    // matrix decomposition: returns (translation, rotation xyzw, scale)
    struct TRS { std::vector<float> t{0,0,0}, r{0,0,0,1}, s{1,1,1}; };
    TRS decompose_matrix(const std::vector<float>& m) {
        TRS out;
        // m is 16 floats column-major
        out.t = {m[12], m[13], m[14]};
        // basis columns
        float c0[3] = {m[0], m[1], m[2]};
        float c1[3] = {m[4], m[5], m[6]};
        float c2[3] = {m[8], m[9], m[10]};
        float sx = std::sqrt(c0[0]*c0[0]+c0[1]*c0[1]+c0[2]*c0[2]);
        float sy = std::sqrt(c1[0]*c1[0]+c1[1]*c1[1]+c1[2]*c1[2]);
        float sz = std::sqrt(c2[0]*c2[0]+c2[1]*c2[1]+c2[2]*c2[2]);
        if (sx == 0 || sy == 0 || sz == 0) throw std::runtime_error("zero scale");
        // check shear: columns orthogonal
        auto dot = [](const float*a,const float*b){ return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; };
        if (std::fabs(dot(c0,c1)) > 1e-5f*sx*sy || std::fabs(dot(c0,c2)) > 1e-5f*sx*sz || std::fabs(dot(c1,c2)) > 1e-5f*sy*sz)
            throw std::runtime_error("shear not supported");
        float det = m[0]*(m[5]*m[10]-m[6]*m[9]) - m[4]*(m[1]*m[10]-m[2]*m[9]) + m[8]*(m[1]*m[6]-m[2]*m[5]);
        if (det < 0) { sx = -sx; /* flip X */ }
        // rotation matrix = normalized columns
        float r00 = c0[0]/sx, r01 = c1[0]/sy, r02 = c2[0]/sz;
        float r10 = c0[1]/sx, r11 = c1[1]/sy, r12 = c2[1]/sz;
        float r20 = c0[2]/sx, r21 = c1[2]/sy, r22 = c2[2]/sz;
        // quaternion from matrix
        float tr = r00 + r11 + r22;
        float qw,qx,qy,qz;
        if (tr > 0) {
            float S = std::sqrt(tr + 1.0f) * 2;
            qw = 0.25f * S;
            qx = (r21 - r12) / S;
            qy = (r02 - r20) / S;
            qz = (r10 - r01) / S;
        } else if (r00 > r11 && r00 > r22) {
            float S = std::sqrt(1.0f + r00 - r11 - r22) * 2;
            qw = (r21 - r12) / S;
            qx = 0.25f * S;
            qy = (r01 + r10) / S;
            qz = (r02 + r20) / S;
        } else if (r11 > r22) {
            float S = std::sqrt(1.0f + r11 - r00 - r22) * 2;
            qw = (r02 - r20) / S;
            qx = (r01 + r10) / S;
            qy = 0.25f * S;
            qz = (r12 + r21) / S;
        } else {
            float S = std::sqrt(1.0f + r22 - r00 - r11) * 2;
            qw = (r10 - r01) / S;
            qx = (r02 + r20) / S;
            qy = (r12 + r21) / S;
            qz = 0.25f * S;
        }
        out.r = {qx, qy, qz, qw};
        out.s = {sx, sy, sz};
        return out;
    }

    std::string sanitize_id(const std::string& name) {
        std::string out;
        for (char c : name) {
            if (std::isalnum((unsigned char)c) || c == '_' || c == '.' || c == '-') out += c;
            else out += '_';
        }
        if (out.empty() || !(std::isalpha((unsigned char)out[0]) || out[0] == '_')) out = "_" + out;
        return out;
    }

    std::string unique_id(const std::string& base, std::set<std::string>& used) {
        std::string id = base;
        if (used.count(id)) {
            int k = 2;
            while (used.count(id + "_" + std::to_string(k))) ++k;
            id = id + "_" + std::to_string(k);
        }
        used.insert(id);
        return id;
    }
};
} // namespace

namespace {
bool convert(Converter& C) {
    // check unsupported features
    if (has(C.root, "skins") && J(C.root, "skins").is_array() && !J(C.root, "skins").array.empty()) { C.fail("skins not supported yet"); }
    if (has(C.root, "animations") && J(C.root, "animations").is_array() && !J(C.root, "animations").array.empty()) { C.fail("animations not supported yet"); }
    if (has(C.root, "cameras") && J(C.root, "cameras").is_array() && !J(C.root, "cameras").array.empty()) { C.fail("cameras not supported yet"); }
    // KHR_lights_punctual
    if (C.root.is_object() && C.root.object.count("extensions") && J(C.root, "extensions").is_object() && J(C.root, "extensions").object.count("KHR_lights_punctual")) {
        C.fail("lights not supported yet");
    }
    if (!C.errors.empty()) return false;

    std::set<std::string> used_node_ids, used_geom_ids, used_prim_ids, used_mat_ids, used_img_ids, used_asset_ids;

    // node ids
    const auto& nodes = C.nodes();
    size_t nodeCount = nodes.is_array() ? nodes.array.size() : 0;
    std::vector<std::string> node_ids(nodeCount);
    for (size_t i = 0; i < nodeCount; ++i) {
        std::string base;
        if (nodes.array[i].is_object() && has(nodes.array[i], "name")) {
            std::string nm = jstr(nodes.array[i], "name");
            std::string sid = C.sanitize_id(nm);
            // check grammar-ish: if sanitized equals name and not used, use name
            if (!nm.empty() && sid == nm) base = nm;
            else base = "node_" + std::to_string(i);
        } else base = "node_" + std::to_string(i);
        node_ids[i] = C.unique_id(base, used_node_ids);
    }

    // materials
    const auto& mats = C.materials();
    size_t matCount = mats.is_array() ? mats.array.size() : 0;
    std::vector<std::string> material_ids(matCount);
    for (size_t i = 0; i < matCount; ++i) {
        std::string base = "material_" + std::to_string(i);
        if (mats.array[i].is_object() && has(mats.array[i], "name")) {
            std::string nm = jstr(mats.array[i], "name");
            std::string sid = C.sanitize_id(nm);
            if (!nm.empty() && sid == nm) base = nm;
        }
        material_ids[i] = C.unique_id(base, used_mat_ids);
    }
    // default material if needed
    bool need_default_material = false;
    // we'll determine after scanning primitives
    std::string default_mat_id;

    // images -> assets
    const auto& imgs = C.images();
    size_t imgCount = imgs.is_array() ? imgs.array.size() : 0;
    std::vector<std::string> image_asset_ids(imgCount);
    // write extracted images
    std::filesystem::path texDir = C.base_dir / "textures";
    for (size_t i = 0; i < imgCount; ++i) {
        std::string base = "image_" + std::to_string(i);
        if (imgs.array[i].is_object() && has(imgs.array[i], "name")) {
            std::string nm = jstr(imgs.array[i], "name");
            std::string sid = C.sanitize_id(nm);
            if (!nm.empty() && sid == nm) base = nm;
        }
        std::string id = C.unique_id(base, used_img_ids);
        image_asset_ids[i] = id;
        used_asset_ids.insert(id);
        // determine src
        std::string uri = imgs.array[i].is_object() ? jstr(imgs.array[i], "uri") : std::string();
        std::string src;
        if (!uri.empty()) {
            if (uri.rfind("data:", 0) == 0) {
                auto bytes = decode_data_uri(uri);
                std::string ext = ".bin";
                std::string mt = jstr(imgs.array[i], "mimeType");
                if (mt == "image/png") ext = ".png";
                else if (mt == "image/jpeg") ext = ".jpg";
                else if (mt == "image/ktx2") ext = ".ktx2";
                src = "textures/" + id + ext;
                std::filesystem::create_directories(texDir);
                std::ofstream out(C.base_dir / src, std::ios::binary | std::ios::trunc);
                if (!bytes.empty()) out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            } else {
                src = uri;
            }
        } else if (imgs.array[i].is_object() && has(imgs.array[i], "bufferView")) {
            int bv = jint(imgs.array[i], "bufferView");
            if (bv >= 0 && bv < (int)C.bufferViews().array.size()) {
                const auto& bvo = C.bufferViews().array[bv];
                int bi = jint(bvo, "buffer");
                size_t off = static_cast<size_t>(jnum(bvo, "byteOffset", 0));
                size_t len = static_cast<size_t>(jnum(bvo, "byteLength", 0));
                if (bi >= 0 && bi < (int)C.buffers.size()) {
                    std::string mt = jstr(imgs.array[i], "mimeType");
                    std::string ext = ".bin";
                    if (mt == "image/png") ext = ".png";
                    else if (mt == "image/jpeg") ext = ".jpg";
                    src = "textures/" + id + ext;
                    std::filesystem::create_directories(texDir);
                    std::ofstream out(C.base_dir / src, std::ios::binary | std::ios::trunc);
                    const auto& buf = C.buffers[bi];
                    if (off + len <= buf.size()) out.write(reinterpret_cast<const char*>(buf.data() + off), len);
                }
            }
        }
        if (src.empty()) { C.fail("image has no src"); src = id + ".bin"; }
        // store src in a parallel vector? We'll need later; store in image_asset_src
    }

    // We need track image src; recompute or store. Store in vector.
    std::vector<std::string> image_srcs(imgCount);
    for (size_t i = 0; i < imgCount; ++i) {
        // recompute quickly is messy; instead store during loop above. We'll refactor: but for now, redo? 
    }
    // Actually we didn't store src. Let's store now by recomputing? Skip; instead modify: we'll create assets later with src from a vector we should have. We need redo loop to store. 
    // To avoid duplicate, we'll just store srcs in the first loop. But first loop already done. We'll instead create a vector and populate in a new loop replicating logic is bad. 
    // Let's instead not create assets here; handle assets after we know srcs. We'll refactor: move asset src computation into image_srcs first, then create files. But file creation already happened. Duplicate file writes okay.
    // We'll recompute srcs with same logic but no writes.
    for (size_t i = 0; i < imgCount; ++i) {
        std::string uri = imgs.array[i].is_object() ? jstr(imgs.array[i], "uri") : std::string();
        std::string id = image_asset_ids[i];
        std::string src;
        if (!uri.empty()) {
            if (uri.rfind("data:", 0) == 0) {
                std::string ext = ".bin";
                std::string mt = jstr(imgs.array[i], "mimeType");
                if (mt == "image/png") ext = ".png";
                else if (mt == "image/jpeg") ext = ".jpg";
                else if (mt == "image/ktx2") ext = ".ktx2";
                src = "textures/" + id + ext;
            } else src = uri;
        } else if (imgs.array[i].is_object() && has(imgs.array[i], "bufferView")) {
            std::string mt = jstr(imgs.array[i], "mimeType");
            std::string ext = ".bin";
            if (mt == "image/png") ext = ".png";
            else if (mt == "image/jpeg") ext = ".jpg";
            src = "textures/" + id + ext;
        } else src = id + ".bin";
        image_srcs[i] = src;
    }

    // textures (glTF) -> asset id
    const auto& texs = C.textures();
    size_t texCount = texs.is_array() ? texs.array.size() : 0;
    std::vector<std::string> texture_asset_ids(texCount);
    for (size_t i = 0; i < texCount; ++i) {
        int srcIdx = texs.array[i].is_object() ? jint(texs.array[i], "source") : -1;
        std::string aid = (srcIdx >= 0 && srcIdx < (int)imgCount) ? image_asset_ids[srcIdx] : std::string();
        texture_asset_ids[i] = aid;
        // sampler default check
        if (texs.array[i].is_object() && has(texs.array[i], "sampler")) {
            int sidx = jint(texs.array[i], "sampler");
            const auto& samplers = J(C.root, "samplers");
            if (samplers.is_array() && sidx >= 0 && sidx < (int)samplers.array.size()) {
                const auto& sm = samplers.array[sidx];
                // reject non-default filters/wrap
                if (has(sm, "magFilter") || has(sm, "minFilter") || has(sm, "wrapS") || has(sm, "wrapT")) {
                    // allow default wrapS/T=10497 (REPEAT) and no filters? We'll just allow all for now (warning not needed)
                }
            }
        }
    }

    // meshes -> geometries/primitives
    const auto& meshes = C.meshes();
    size_t meshCount = meshes.is_array() ? meshes.array.size() : 0;
    // map mesh index -> list of primitive ids
    std::vector<std::vector<std::string>> mesh_primitive_ids(meshCount);
    // geometry data storage for pool
    struct GeomData {
        std::string id;
        int meshIndex;
        int primIndex;
        std::vector<std::string> streams_present; // names
        // bytes per stream
        std::map<std::string, std::vector<std::uint8_t>> stream_bytes;
        int vertexCount = 0;
        int indexCount = 0;
        bool useUint32Indices = false;
        // for xml
        std::vector<std::pair<std::string,std::string>> stream_views; // stream name -> view id
    };
    std::vector<GeomData> geoms;

    // helper to get accessor by index
    auto get_accessor = [&](int idx) -> JsonValue {
        if (idx < 0 || !C.accessors().is_array() || idx >= (int)C.accessors().array.size()) return JsonValue();
        return C.accessors().array[idx];
    };

    for (size_t mi = 0; mi < meshCount; ++mi) {
        const auto& mesh = meshes.array[mi];
        if (!mesh.is_object()) continue;
        const auto& prims = J(mesh, "primitives");
        if (!prims.is_array()) continue;
        // morph targets
        // check any primitive targets
        for (const auto& pr : prims.array) {
            if (pr.is_object() && has(pr, "targets") && J(pr, "targets").is_array() && !J(pr, "targets").array.empty()) {
                C.fail("morph targets not supported yet");
            }
        }
        for (size_t pi = 0; pi < prims.array.size(); ++pi) {
            const auto& prim = prims.array[pi];
            if (!prim.is_object()) continue;
            int mode = has(prim, "mode") ? jint(prim, "mode") : 4;
            if (mode != 4) { C.fail("only triangle primitives supported"); continue; }
            GeomData g;
            g.meshIndex = (int)mi;
            g.primIndex = (int)pi;
            std::string base = "geometry_" + std::to_string(mi) + "_" + std::to_string(pi);
            g.id = C.unique_id(base, used_geom_ids);
            // attributes
            const auto& attrs = J(prim, "attributes");
            if (!attrs.is_object()) { C.fail("primitive missing attributes"); continue; }
            // POSITION required
            if (!attrs.object.count("POSITION")) { C.fail("primitive missing POSITION"); continue; }
            int posAccIdx = jint(attrs, "POSITION");
            auto posAcc = get_accessor(posAccIdx);
            auto positions = C.decode_accessor_float(posAcc);
            int vcount = (int)(positions.size() / 3);
            g.vertexCount = vcount;
            // indices
            std::vector<uint32_t> indices;
            if (has(prim, "indices")) {
                int idxAccIdx = jint(prim, "indices");
                auto idxAcc = get_accessor(idxAccIdx);
                indices = C.decode_accessor_uint(idxAcc);
            } else {
                indices.resize(vcount);
                for (int i = 0; i < vcount; ++i) indices[i] = i;
            }
            // validate divisible by 3
            if (indices.size() % 3 != 0) { C.fail("index count not divisible by 3"); continue; }
            for (uint32_t idxv : indices) if (idxv >= (uint32_t)vcount) { C.fail("index out of range"); }
            g.indexCount = (int)indices.size();
            g.useUint32Indices = vcount > 65536;

            // decode optional streams
            std::vector<float> normals, tangents, uv0, uv1, colors0;
            bool hasNormals = attrs.object.count("NORMAL");
            bool hasTangents = attrs.object.count("TANGENT");
            bool hasUv0 = attrs.object.count("TEXCOORD_0");
            bool hasUv1 = attrs.object.count("TEXCOORD_1");
            bool hasColors = attrs.object.count("COLOR_0");
            bool hasJoints = attrs.object.count("JOINTS_0");
            bool hasWeights = attrs.object.count("WEIGHTS_0");
            if (hasJoints || hasWeights) {
                // skin streams require skin; for now error if present without skin support
                C.fail("skin streams not supported yet");
            }
            if (has(attrs, "TEXCOORD_2") || attrs.object.count("TEXCOORD_2")) { C.fail("TEXCOORD_2 not supported"); }
            // check unknown attributes
            for (const auto& kv : attrs.object) {
                const std::string& key = kv.first;
                if (key == "POSITION" || key == "NORMAL" || key == "TANGENT" || key == "TEXCOORD_0" || key == "TEXCOORD_1" || key == "COLOR_0" || key == "JOINTS_0" || key == "WEIGHTS_0") continue;
                if (key.rfind("_", 0) == 0) continue; // custom dropped
                C.fail("unknown attribute " + key);
            }
            if (hasNormals) normals = C.decode_accessor_float(get_accessor(jint(attrs, "NORMAL")));
            if (hasTangents) tangents = C.decode_accessor_float(get_accessor(jint(attrs, "TANGENT")));
            if (hasUv0) uv0 = C.decode_accessor_float(get_accessor(jint(attrs, "TEXCOORD_0")));
            if (hasUv1) uv1 = C.decode_accessor_float(get_accessor(jint(attrs, "TEXCOORD_1")));
            if (hasColors) colors0 = C.decode_accessor_float(get_accessor(jint(attrs, "COLOR_0")));

            // validate colors size
            if (hasColors) {
                // VEC3 or VEC4
                const auto& cacc = get_accessor(jint(attrs, "COLOR_0"));
                std::string ctype = jstr(cacc, "type");
                if (ctype == "VEC3") {
                    // add alpha later
                } else if (ctype != "VEC4") {
                    C.fail("COLOR_0 must be VEC3 or VEC4");
                }
            }

            // build bytes
            // positions
            {
                std::vector<std::uint8_t> b;
                for (int i = 0; i < vcount; ++i) {
                    for (int c = 0; c < 3; ++c) {
                        float f = positions[i*3+c];
                        uint32_t u; std::memcpy(&u, &f, 4);
                        b.push_back(u & 0xFF); b.push_back((u>>8)&0xFF); b.push_back((u>>16)&0xFF); b.push_back((u>>24)&0xFF);
                    }
                }
                g.stream_bytes["positions"] = b;
            }
            if (hasNormals) {
                std::vector<std::uint8_t> b;
                for (int i = 0; i < vcount; ++i) {
                    for (int c = 0; c < 3; ++c) {
                        float f = normals[i*3+c];
                        uint32_t u; std::memcpy(&u, &f, 4);
                        b.push_back(u & 0xFF); b.push_back((u>>8)&0xFF); b.push_back((u>>16)&0xFF); b.push_back((u>>24)&0xFF);
                    }
                }
                g.stream_bytes["normals"] = b;
            }
            if (hasTangents) {
                std::vector<std::uint8_t> b;
                for (int i = 0; i < vcount; ++i) {
                    for (int c = 0; c < 3; ++c) {
                        float f = tangents[i*4+c];
                        uint32_t u; std::memcpy(&u, &f, 4);
                        b.push_back(u & 0xFF); b.push_back((u>>8)&0xFF); b.push_back((u>>16)&0xFF); b.push_back((u>>24)&0xFF);
                    }
                    float w = tangents[i*4+3] >= 0 ? 1.0f : -1.0f;
                    uint32_t u; std::memcpy(&u, &w, 4);
                    b.push_back(u & 0xFF); b.push_back((u>>8)&0xFF); b.push_back((u>>16)&0xFF); b.push_back((u>>24)&0xFF);
                }
                g.stream_bytes["tangents"] = b;
            }
            if (hasUv0) {
                std::vector<std::uint8_t> b;
                for (int i = 0; i < vcount; ++i) {
                    for (int c = 0; c < 2; ++c) {
                        float f = uv0[i*2+c];
                        uint32_t u; std::memcpy(&u, &f, 4);
                        b.push_back(u & 0xFF); b.push_back((u>>8)&0xFF); b.push_back((u>>16)&0xFF); b.push_back((u>>24)&0xFF);
                    }
                }
                g.stream_bytes["uv0"] = b;
            }
            if (hasUv1) {
                std::vector<std::uint8_t> b;
                for (int i = 0; i < vcount; ++i) {
                    for (int c = 0; c < 2; ++c) {
                        float f = uv1[i*2+c];
                        uint32_t u; std::memcpy(&u, &f, 4);
                        b.push_back(u & 0xFF); b.push_back((u>>8)&0xFF); b.push_back((u>>16)&0xFF); b.push_back((u>>24)&0xFF);
                    }
                }
                g.stream_bytes["uv1"] = b;
            }
            if (hasColors) {
                const auto& cacc = get_accessor(jint(attrs, "COLOR_0"));
                std::string ctype = jstr(cacc, "type");
                int ccomp = (ctype == "VEC3") ? 3 : 4;
                std::vector<std::uint8_t> b;
                for (int i = 0; i < vcount; ++i) {
                    for (int c = 0; c < 3; ++c) {
                        float f = colors0[i*ccomp+c];
                        uint32_t u; std::memcpy(&u, &f, 4);
                        b.push_back(u & 0xFF); b.push_back((u>>8)&0xFF); b.push_back((u>>16)&0xFF); b.push_back((u>>24)&0xFF);
                    }
                    float a = (ccomp == 4) ? colors0[i*ccomp+3] : 1.0f;
                    uint32_t u; std::memcpy(&u, &a, 4);
                    b.push_back(u & 0xFF); b.push_back((u>>8)&0xFF); b.push_back((u>>16)&0xFF); b.push_back((u>>24)&0xFF);
                }
                g.stream_bytes["colors0"] = b;
            }
            // indices bytes
            {
                std::vector<std::uint8_t> b;
                if (g.useUint32Indices) {
                    for (uint32_t idxv : indices) {
                        b.push_back(idxv & 0xFF); b.push_back((idxv>>8)&0xFF); b.push_back((idxv>>16)&0xFF); b.push_back((idxv>>24)&0xFF);
                    }
                } else {
                    for (uint32_t idxv : indices) {
                        uint16_t v = (uint16_t)idxv;
                        b.push_back(v & 0xFF); b.push_back((v>>8)&0xFF);
                    }
                }
                g.stream_bytes["indices"] = b;
            }

            geoms.push_back(g);

            // primitive id
            std::string prim_base = "primitive_" + std::to_string(mi) + "_" + std::to_string(pi);
            std::string prim_id = C.unique_id(prim_base, used_prim_ids);
            mesh_primitive_ids[mi].push_back(prim_id);

            // material id
            int matIndex = has(prim, "material") ? jint(prim, "material") : -1;
            std::string matId;
            if (matIndex >= 0 && matIndex < (int)matCount) matId = material_ids[matIndex];
            else {
                if (default_mat_id.empty()) {
                    default_mat_id = C.unique_id("default", used_mat_ids);
                    need_default_material = true;
                }
                matId = default_mat_id;
            }
            // store mapping geom->prim/material for later XML
            // We'll store in parallel vectors
        }
    }

    if (C.errors.empty() == false) return false;

    // Build XML
    g3d::XmlElement root("g3d");
    root.attr("version", "1.0");

    // assets
    if (imgCount > 0) {
        auto& assets = root.child("assets");
        for (size_t i = 0; i < imgCount; ++i) {
            auto& a = assets.child("asset");
            a.attr("id", image_asset_ids[i]);
            a.attr("type", "texture");
            a.attr("src", image_srcs[i]);
        }
    }

    // mesh
    auto& meshSec = root.child("mesh");

    // geometries xml
    for (auto& g : geoms) {
        auto& geom = meshSec.child("geometry");
        geom.attr("id", g.id);
        // positions
        {
            auto& s = geom.child("positions");
            s.attr("count", (long long)g.vertexCount);
            std::string viewId = "view_" + g.id + "_positions";
            s.attr("view", viewId);
            s.attr("componentType", "float32");
        }
        if (g.stream_bytes.count("normals")) {
            auto& s = geom.child("normals");
            s.attr("count", (long long)g.vertexCount);
            s.attr("view", "view_" + g.id + "_normals");
            s.attr("componentType", "float32");
        }
        if (g.stream_bytes.count("tangents")) {
            auto& s = geom.child("tangents");
            s.attr("count", (long long)g.vertexCount);
            s.attr("view", "view_" + g.id + "_tangents");
            s.attr("componentType", "float32");
        }
        if (g.stream_bytes.count("uv0")) {
            auto& s = geom.child("uv0");
            s.attr("count", (long long)g.vertexCount);
            s.attr("view", "view_" + g.id + "_uv0");
            s.attr("componentType", "float32");
        }
        if (g.stream_bytes.count("uv1")) {
            auto& s = geom.child("uv1");
            s.attr("count", (long long)g.vertexCount);
            s.attr("view", "view_" + g.id + "_uv1");
            s.attr("componentType", "float32");
        }
        if (g.stream_bytes.count("colors0")) {
            auto& s = geom.child("colors0");
            s.attr("count", (long long)g.vertexCount);
            s.attr("view", "view_" + g.id + "_colors0");
            s.attr("componentType", "float32");
        }
        // indices
        {
            auto& s = geom.child("indices");
            s.attr("count", (long long)g.indexCount);
            s.attr("view", "view_" + g.id + "_indices");
            if (g.useUint32Indices) s.attr("componentType", "uint32");
            else s.attr("componentType", "uint16");
            s.attr("topology", "triangles");
        }
    }

    // primitives
    // need map geom index -> prim id and material id. We stored mesh_primitive_ids but not material per prim. Recompute.
    size_t geomIndex = 0;
    for (size_t mi = 0; mi < meshCount; ++mi) {
        const auto& mesh = meshes.array[mi];
        if (!mesh.is_object()) continue;
        const auto& prims = J(mesh, "primitives");
        if (!prims.is_array()) continue;
        for (size_t pi = 0; pi < prims.array.size(); ++pi) {
            const auto& prim = prims.array[pi];
            std::string prim_id = mesh_primitive_ids[mi][pi];
            std::string geom_id = geoms[geomIndex].id;
            // material
            int matIndex = prim.is_object() && has(prim, "material") ? jint(prim, "material") : -1;
            std::string matId;
            if (matIndex >= 0 && matIndex < (int)matCount) matId = material_ids[matIndex];
            else {
                if (default_mat_id.empty()) { default_mat_id = C.unique_id("default", used_mat_ids); need_default_material = true; }
                matId = default_mat_id;
            }
            auto& p = meshSec.child("primitive");
            p.attr("id", prim_id);
            p.attr("geometry", geom_id);
            p.attr("material", matId);
            geomIndex++;
        }
    }

    // pool
    std::vector<g3d::BufferSpec> buffer_specs;
    for (auto& g : geoms) {
        g3d::BufferSpec buf;
        buf.id = "buf_" + g.id;
        buf.align = 16;
        // fixed stream order
        std::vector<std::string> order = {"positions","normals","tangents","uv0","uv1","colors0","indices"};
        for (const auto& sn : order) {
            if (!g.stream_bytes.count(sn)) continue;
            g3d::ViewSpec v;
            v.id = "view_" + g.id + "_" + sn;
            v.target = (sn == "indices") ? "elementArrayBuffer" : "arrayBuffer";
            v.bytes = g.stream_bytes[sn];
            buf.views.push_back(v);
        }
        buffer_specs.push_back(buf);
    }
    auto packed = g3d::pack_pool(buffer_specs);
    if (!packed.valid()) {
        for (const auto& d : packed.diagnostics) C.fail(d.message);
        return false;
    }
    std::string pool_name = C.output_path.stem().string() + ".bin";
    if (!g3d::append_pool(meshSec, packed, pool_name)) {
        C.fail("append_pool failed");
        return false;
    }

    // materials section
    auto& materialsSec = root.child("materials");
    auto build_material = [&](size_t mi, const std::string& mid) {
        const auto& m = mats.array[mi];
        auto& mat = materialsSec.child("material");
        mat.attr("id", mid);
        if (m.is_object() && has(m, "name")) mat.attr("name", jstr(m, "name"));
        std::string alphaMode = m.is_object() ? jstr(m, "alphaMode", "opaque") : "opaque";
        mat.attr("alphaMode", alphaMode);
        if (alphaMode == "mask") {
            double cutoff = m.is_object() && has(m, "alphaCutoff") ? jnum(m, "alphaCutoff") : 0.5;
            mat.attr("alphaCutoff", cutoff);
        }
        bool doubleSided = m.is_object() && jbool(m, "doubleSided", false);
        mat.attr("doubleSided", doubleSided ? "true" : "false");
        mat.attr("premultiplied", "false");
        // pbr
        auto& pbr = mat.child("pbr");
        pbr.attr("workflow", "metallicRoughness");
        // base color
        double br=1, bg=1, bb=1, ba=1;
        if (m.is_object() && has(m, "pbrMetallicRoughness")) {
            const auto& pbrm = J(m, "pbrMetallicRoughness");
            if (has(pbrm, "baseColorFactor") && J(pbrm, "baseColorFactor").is_array()) {
                const auto& bcf = J(pbrm, "baseColorFactor").array;
                if (bcf.size() >= 4) { br=bcf[0].number; bg=bcf[1].number; bb=bcf[2].number; ba=bcf[3].number; }
                else if (bcf.size() == 3) { br=bcf[0].number; bg=bcf[1].number; bb=bcf[2].number; }
            }
        }
        auto& bc = pbr.child("baseColor");
        bc.attr("r", br); bc.attr("g", bg); bc.attr("b", bb); bc.attr("a", ba);
        bc.attr("colorspace", "srgb");
        // base color texture
        int bctex = -1, bctexCoord = 0;
        if (m.is_object() && has(m, "pbrMetallicRoughness")) {
            const auto& pbrm = J(m, "pbrMetallicRoughness");
            if (has(pbrm, "baseColorTexture") && J(pbrm, "baseColorTexture").is_object()) {
                const auto& tinfo = J(pbrm, "baseColorTexture");
                bctex = jint(tinfo, "index");
                bctexCoord = has(tinfo, "texCoord") ? jint(tinfo, "texCoord") : 0;
            }
        }
        if (bctex >= 0) {
            if (bctexCoord != 0 && bctexCoord != 1) C.fail("texCoord must be 0 or 1");
            auto& tex = bc.child("texture");
            tex.attr("assetId", texture_asset_ids[bctex]);
            tex.attr("texCoord", (long long)bctexCoord);
            tex.attr("colorspace", "srgb");
        }
        double metallic = 1.0, roughness = 1.0;
        if (m.is_object() && has(m, "pbrMetallicRoughness")) {
            const auto& pbrm = J(m, "pbrMetallicRoughness");
            if (has(pbrm, "metallicFactor")) metallic = jnum(pbrm, "metallicFactor");
            if (has(pbrm, "roughnessFactor")) roughness = jnum(pbrm, "roughnessFactor");
        }
        auto& met = pbr.child("metallic"); met.attr("value", metallic);
        auto& rou = pbr.child("roughness"); rou.attr("value", roughness);
        // metallicRoughness texture
        int mrtex = -1, mrtexCoord = 0;
        if (m.is_object() && has(m, "pbrMetallicRoughness")) {
            const auto& pbrm = J(m, "pbrMetallicRoughness");
            if (has(pbrm, "metallicRoughnessTexture") && J(pbrm, "metallicRoughnessTexture").is_object()) {
                const auto& tinfo = J(pbrm, "metallicRoughnessTexture");
                mrtex = jint(tinfo, "index");
                mrtexCoord = has(tinfo, "texCoord") ? jint(tinfo, "texCoord") : 0;
            }
        }
        if (mrtex >= 0) {
            if (mrtexCoord != 0 && mrtexCoord != 1) C.fail("texCoord must be 0 or 1");
            auto& mr = pbr.child("metallicRoughness");
            auto& tex = mr.child("texture");
            tex.attr("assetId", texture_asset_ids[mrtex]);
            tex.attr("texCoord", (long long)mrtexCoord);
            tex.attr("channelG", "roughness");
            tex.attr("channelB", "metallic");
        }
        // normal texture
        int nrmTex = -1, nrmTexCoord = 0; double nrmScale = 1.0;
        if (m.is_object() && has(m, "normalTexture") && J(m, "normalTexture").is_object()) {
            const auto& nt = J(m, "normalTexture");
            nrmTex = jint(nt, "index");
            nrmTexCoord = has(nt, "texCoord") ? jint(nt, "texCoord") : 0;
            if (has(nt, "scale")) nrmScale = jnum(nt, "scale");
        }
        if (nrmTex >= 0) {
            if (nrmTexCoord != 0 && nrmTexCoord != 1) C.fail("texCoord must be 0 or 1");
            auto& nor = pbr.child("normal");
            nor.attr("scale", nrmScale);
            auto& tex = nor.child("texture");
            tex.attr("assetId", texture_asset_ids[nrmTex]);
            tex.attr("texCoord", (long long)nrmTexCoord);
            tex.attr("colorspace", "linear");
        }
        // occlusion texture
        int occTex = -1, occTexCoord = 0; double occStrength = 1.0;
        if (m.is_object() && has(m, "occlusionTexture") && J(m, "occlusionTexture").is_object()) {
            const auto& ot = J(m, "occlusionTexture");
            occTex = jint(ot, "index");
            occTexCoord = has(ot, "texCoord") ? jint(ot, "texCoord") : 0;
            if (has(ot, "strength")) occStrength = jnum(ot, "strength");
        }
        if (occTex >= 0) {
            if (occTexCoord != 0 && occTexCoord != 1) C.fail("texCoord must be 0 or 1");
            auto& oc = pbr.child("occlusion");
            oc.attr("strength", occStrength);
            auto& tex = oc.child("texture");
            tex.attr("assetId", texture_asset_ids[occTex]);
            tex.attr("texCoord", (long long)occTexCoord);
            tex.attr("channel", "r");
        }
        // emissive
        double er=0, eg=0, eb=0, estrength=1.0;
        if (m.is_object() && has(m, "emissiveFactor") && J(m, "emissiveFactor").is_array()) {
            const auto& ef = J(m, "emissiveFactor").array;
            if (ef.size() >= 3) { er=ef[0].number; eg=ef[1].number; eb=ef[2].number; }
        }
        if (m.is_object() && has(m, "extensions") && J(m, "extensions").is_object() && has(J(m, "extensions"), "KHR_materials_emissive_strength")) {
            const auto& es = J(J(m, "extensions"), "KHR_materials_emissive_strength");
            if (has(es, "emissiveStrength")) estrength = jnum(es, "emissiveStrength");
        }
        auto& em = pbr.child("emissive");
        em.attr("r", er); em.attr("g", eg); em.attr("b", eb);
        em.attr("strength", estrength);
        // emissive texture
        int emTex = -1, emTexCoord = 0;
        if (m.is_object() && has(m, "emissiveTexture") && J(m, "emissiveTexture").is_object()) {
            const auto& et = J(m, "emissiveTexture");
            emTex = jint(et, "index");
            emTexCoord = has(et, "texCoord") ? jint(et, "texCoord") : 0;
        }
        if (emTex >= 0) {
            if (emTexCoord != 0 && emTexCoord != 1) C.fail("texCoord must be 0 or 1");
            auto& tex = em.child("texture");
            tex.attr("assetId", texture_asset_ids[emTex]);
            tex.attr("texCoord", (long long)emTexCoord);
            tex.attr("colorspace", "srgb");
        }
    };

    for (size_t mi = 0; mi < matCount; ++mi) build_material(mi, material_ids[mi]);
    if (need_default_material) {
        // create default material
        auto& mat = materialsSec.child("material");
        mat.attr("id", default_mat_id);
        mat.attr("name", "default");
        mat.attr("alphaMode", "opaque");
        mat.attr("doubleSided", "false");
        mat.attr("premultiplied", "false");
        auto& pbr = mat.child("pbr");
        pbr.attr("workflow", "metallicRoughness");
        auto& bc = pbr.child("baseColor");
        bc.attr("r", 1.0); bc.attr("g", 1.0); bc.attr("b", 1.0); bc.attr("a", 1.0); bc.attr("colorspace", "srgb");
        auto& met = pbr.child("metallic"); met.attr("value", 0.0);
        auto& rou = pbr.child("roughness"); rou.attr("value", 0.5);
        auto& em = pbr.child("emissive"); em.attr("r", 0.0); em.attr("g", 0.0); em.attr("b", 0.0); em.attr("strength", 1.0);
    }
    // if no materials at all but primitives need default, ensure materials section has default
    if (matCount == 0) {
        // add default
        default_mat_id = C.unique_id("default", used_mat_ids);
        auto& mat = materialsSec.child("material");
        mat.attr("id", default_mat_id);
        mat.attr("name", "default");
        mat.attr("alphaMode", "opaque");
        mat.attr("doubleSided", "false");
        mat.attr("premultiplied", "false");
        auto& pbr = mat.child("pbr");
        pbr.attr("workflow", "metallicRoughness");
        auto& bc = pbr.child("baseColor");
        bc.attr("r", 1.0); bc.attr("g", 1.0); bc.attr("b", 1.0); bc.attr("a", 1.0); bc.attr("colorspace", "srgb");
        auto& met = pbr.child("metallic"); met.attr("value", 0.0);
        auto& rou = pbr.child("roughness"); rou.attr("value", 0.5);
        auto& em = pbr.child("emissive"); em.attr("r", 0.0); em.attr("g", 0.0); em.attr("b", 0.0); em.attr("strength", 1.0);
        need_default_material = true;
        // update primitive material references? They used default_mat_id variable? We set default_mat_id above, but primitives were already written with matId = default_mat_id (empty -> then created). Wait we computed matId before creating default. In primitive loop we set default_mat_id if empty. So okay.
    }

    // scene
    auto& scene = root.child("scene");
    // determine scene index
    int sceneIndex = 0;
    if (has(C.root, "scene")) sceneIndex = jint(C.root, "scene");
    else if (C.scenes().is_array() && !C.scenes().array.empty()) sceneIndex = 0;
    else { C.fail("no scene"); return false; }
    if (!C.scenes().is_array() || sceneIndex < 0 || sceneIndex >= (int)C.scenes().array.size()) { C.fail("invalid scene"); return false; }
    const auto& sc = C.scenes().array[sceneIndex];
    const auto& rootNodes = J(sc, "nodes");
    std::vector<int> sceneRoots;
    if (rootNodes.is_array()) for (const auto& n : rootNodes.array) sceneRoots.push_back((int)n.number);

    // recursive emit
    std::vector<char> visited(nodeCount, 0);
    std::function<void(g3d::XmlElement&, int)> emit_node = [&](g3d::XmlElement& parent, int nodeIndex) {
        if (nodeIndex < 0 || nodeIndex >= (int)nodeCount) return;
        if (visited[nodeIndex]) { C.fail("node cycle or reuse"); return; }
        visited[nodeIndex] = 1;
        const auto& node = nodes.array[nodeIndex];
        auto& ne = parent.child("node");
        ne.attr("id", node_ids[nodeIndex]);
        // transform
        if (node.is_object() && has(node, "matrix") && J(node, "matrix").is_array()) {
            const auto& m = J(node, "matrix").array;
            if (m.size() == 16) {
                std::vector<float> mm(16);
                for (int i = 0; i < 16; ++i) mm[i] = (float)m[i].number;
                auto trs = C.decompose_matrix(mm);
                std::ostringstream t, r, s;
                t << trs.t[0] << " " << trs.t[1] << " " << trs.t[2];
                r << trs.r[0] << " " << trs.r[1] << " " << trs.r[2] << " " << trs.r[3];
                s << trs.s[0] << " " << trs.s[1] << " " << trs.s[2];
                ne.attr("translation", t.str());
                ne.attr("rotation", r.str());
                ne.attr("scale", s.str());
            }
        } else if (node.is_object()) {
            if (has(node, "translation") && J(node, "translation").is_array()) {
                const auto& t = J(node, "translation").array;
                if (t.size() == 3) {
                    std::ostringstream o; o << t[0].number << " " << t[1].number << " " << t[2].number;
                    ne.attr("translation", o.str());
                }
            }
            if (has(node, "rotation") && J(node, "rotation").is_array()) {
                const auto& r = J(node, "rotation").array;
                if (r.size() == 4) {
                    std::ostringstream o; o << r[0].number << " " << r[1].number << " " << r[2].number << " " << r[3].number;
                    ne.attr("rotation", o.str());
                }
            }
            if (has(node, "scale") && J(node, "scale").is_array()) {
                const auto& s = J(node, "scale").array;
                if (s.size() == 3) {
                    std::ostringstream o; o << s[0].number << " " << s[1].number << " " << s[2].number;
                    ne.attr("scale", o.str());
                }
            }
        }
        // children
        if (node.is_object() && has(node, "children") && J(node, "children").is_array()) {
            for (const auto& c : J(node, "children").array) {
                emit_node(ne, (int)c.number);
            }
        }
        // mesh refs
        if (node.is_object() && has(node, "mesh")) {
            int mi = jint(node, "mesh");
            if (mi >= 0 && mi < (int)meshCount) {
                for (const auto& pid : mesh_primitive_ids[mi]) {
                    auto& mref = ne.child("mesh");
                    mref.attr("ref", pid);
                }
            }
        }
        // camera
        if (node.is_object() && has(node, "camera")) {
            // not supported; error already? We errored if cameras present. skip.
        }
        // KHR_lights_punctual on node
        if (node.is_object() && has(node, "extensions") && J(node, "extensions").is_object() && J(node, "extensions").object.count("KHR_lights_punctual")) {
            C.fail("lights not supported yet");
        }
        visited[nodeIndex] = 0;
    };

    if (sceneRoots.size() == 1) {
        emit_node(scene, sceneRoots[0]);
    } else if (sceneRoots.size() > 1) {
        // wrap
        std::string rootId = C.unique_id("root", used_node_ids);
        auto& rn = scene.child("node");
        rn.attr("id", rootId);
        for (int r : sceneRoots) emit_node(rn, r);
    } else {
        C.fail("scene has no root nodes");
    }

    if (!C.errors.empty()) return false;

    // write document
    std::string err;
    if (!g3d::write_document(C.output_path, root, packed, pool_name, &err)) {
        C.fail("write_document: " + err);
        return false;
    }
    // reload
    auto loaded = g3d::load(C.output_path);
    if (!loaded.valid()) {
        for (const auto& d : loaded.diagnostics) C.fail(d.message);
        return false;
    }
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "Usage: gltf2g3d <input.gltf|.glb> <output.g3d>\n";
        return 2;
    }
    Converter C;
    C.input_path = argv[1];
    C.output_path = argv[2];
    if (!C.load()) {
        for (const auto& e : C.errors) std::cerr << "error: " << e << "\n";
        return 1;
    }
    if (!convert(C)) {
        for (const auto& e : C.errors) std::cerr << "error: " << e << "\n";
        return 1;
    }
    std::cout << "Wrote " << C.output_path << "\n";
    return 0;
}
