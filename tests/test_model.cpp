#include "g3d/model.hpp"
#include "g3d/writer.hpp"
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {
int failures = 0;

// assert() vanishes under NDEBUG, which Release builds set; the suite must fail
// loudly there too.
void require(bool condition, const std::string& what) {
    if (!condition) { std::printf("FAILED: %s\n", what.c_str()); ++failures; }
}

// A rejected case is expected to report, so it stays quiet. An accepted case that fails
// prints its diagnostics: that is what makes a new rule debuggable in one build.
bool accepts(const std::string& xml) {
    const auto parsed = g3d::parse(xml);
    if (parsed.valid()) return true;
    for (const auto& d : parsed.diagnostics) std::printf("    %s\n", d.message.c_str());
    return false;
}
bool rejects(const std::string& xml) { return !g3d::parse(xml).valid(); }
/// Conforming but noted: the severity split is itself a rule (BINARY.md §4).
bool warns(const std::string& xml) {
    const auto parsed = g3d::parse(xml);
    return parsed.valid() && !parsed.diagnostics.empty();
}

const char* triangle =
    R"(<geometry id="g"><positions count="3">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices></geometry>)";

// Every case states only the rule it tests: `head` goes before <mesh> (metadata, assets,
// skeletons), `mesh_extra` beside the standard triangle, `sections` after materials.
// g/p/m and a one-node scene always exist and may be referenced.
std::string make_doc(const std::string& head = "", const std::string& mesh_extra = "",
                     const std::string& sections = "", const std::string& scene = R"(<node id="root"/>)") {
    return "<g3d version=\"1.0\">" + head + "<mesh>" + triangle + mesh_extra +
           R"(<primitive id="p" geometry="g" material="m"/>)" + "</mesh>" +
           R"(<materials><material id="m"/></materials>)" + sections +
           "<scene>" + scene + "</scene></g3d>";
}

std::string geometry_doc(const std::string& fragment, const std::string& head = "") {
    return make_doc(head, fragment);
}

std::string material_doc(const std::string& body, const std::string& attrs = "", const std::string& head = "") {
    return "<g3d version=\"1.0\">" + head + "<mesh>" + triangle +
           R"(<primitive id="p" geometry="g" material="m"/>)" +
           "</mesh><materials><material id=\"m\"" + attrs + ">" + body +
           "</material></materials><scene><node id=\"root\"><mesh ref=\"p\"/></node></scene></g3d>";
}

// A document whose streams live in the pool.
std::string pooled(const std::string& streams, const std::string& buffers =
                       R"(<buffer id="b" byteOffset="0" byteLength="65536" align="4"/>)",
                   const std::string& views =
                       R"(<bufferView id="v" buffer="b" byteOffset="0" byteLength="36"/>
                          <bufferView id="vi" buffer="b" byteOffset="64" byteLength="6" target="elementArrayBuffer"/>)") {
    return "<g3d version=\"1.0\"><mesh><pool src=\"m.bin\" byteLength=\"65536\">" + buffers + "</pool>" +
           views + "<geometry id=\"g\">" + streams + "</geometry>" +
           R"(<primitive id="p" geometry="g" material="m"/>)" +
           "</mesh><materials><material id=\"m\"/></materials>"
           "<scene><node id=\"root\"><mesh ref=\"p\"/></node></scene></g3d>";
}

const char* variant_set =
    R"(<assets><textureSet id="s"><image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="*" default="true"/></textureSet>)"
    R"(<asset id="t" type="texture" src="a.ktx2"/></assets>)";

const char* array_set =
    R"(<assets><textureSet id="s"><image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="*" default="true"/></textureSet>)"
    R"(<asset id="t" type="texture" src="a.ktx2" kind="2dArray"/></assets>)";

const char* rig =
    R"(<skeletons><skeleton id="rig" nodes="a b"><joint id="a" parent=""/><joint id="b" parent="a"/>)"
    R"(<inverseBindMatrices count="2">1 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1 1 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1</inverseBindMatrices>)"
    R"(</skeleton><skin id="sk" skeleton="rig" maxInfluences="4"><bind node="a" mode="linear"/></skin></skeletons>)";

const char* skin_streams =
    R"(<joints0 count="3">0 0 0 0 0 0 0 0 0 0 0 0</joints0><weights0 count="3">1 1 1 1 1 1 1 1 1 1 1 1</weights0>)";

const std::string good = make_doc();

// ---- pool byte fixtures -------------------------------------------------------------
const std::filesystem::path& pool_fixture_dir() {
    static const auto dir = [] {
        const auto path = std::filesystem::temp_directory_path() / "g3d-pool-test-fixtures";
        std::filesystem::create_directories(path);
        return path;
    }();
    return dir;
}

std::string write_pool_bytes(const std::string& name, const std::vector<uint8_t>& bytes) {
    const auto path = pool_fixture_dir() / (name + ".bin");
    std::ofstream out(path, std::ios::binary);
    if (!bytes.empty()) out.write(reinterpret_cast<const char*>(bytes.data()),
                                  static_cast<std::streamsize>(bytes.size()));
    return path.string();
}

std::string write_pool_doc(const std::string& name, const std::string& xml) {
    const auto path = pool_fixture_dir() / (name + ".g3d");
    std::ofstream out(path, std::ios::binary);
    out << xml;
    return path.string();
}

std::string pool_case(const std::string& name, const std::string& xml,
                      const std::vector<uint8_t>& bytes) {
    write_pool_bytes(name, bytes);
    return write_pool_doc(name, xml);
}

bool load_rejects(const std::string& path, const std::string& needle) {
    const auto doc = g3d::load(path);
    if (doc.valid()) {
        std::printf("    unexpectedly accepted %s\n", path.c_str());
        return false;
    }
    for (const auto& d : doc.diagnostics)
        if (d.message.find(needle) != std::string::npos) return true;
    std::printf("    diagnostics did not contain '%s' for %s:\n", needle.c_str(), path.c_str());
    for (const auto& d : doc.diagnostics)
        std::printf("      %zu: %s\n", d.line, d.message.c_str());
    return false;
}

std::string pool_doc(const std::string& src, long long byte_length, const std::string& buffers,
                     const std::string& views, const std::string& mesh,
                     const std::string& head = "", const std::string& sections = "",
                     const std::string& scene = R"(<node id="root"><mesh ref="p"/></node>)") {
    return "<g3d version=\"1.0\">" + head +
           "<mesh><pool src=\"" + src + "\" byteLength=\"" + std::to_string(byte_length) + "\">" +
           buffers + "</pool>" + views + mesh +
           "</mesh><materials><material id=\"m\"/></materials>" + sections +
           "<scene>" + scene + "</scene></g3d>";
}

const char* small_buffer = R"(<buffer id="b" byteOffset="0" byteLength="80" align="16"/>)";
const char* small_views =
    R"(<bufferView id="v" buffer="b" byteOffset="0" byteLength="36"/>
       <bufferView id="vi" buffer="b" byteOffset="64" byteLength="6" target="elementArrayBuffer"/>)";
const char* small_geometry =
    R"(<geometry id="g"><positions count="3" view="v" componentType="float32"/><indices count="3" view="vi" componentType="uint16" topology="triangles"/></geometry><primitive id="p" geometry="g" material="m"/>)";

std::vector<uint8_t> small_pool_bytes() {
    std::vector<uint8_t> bytes(80, 0);
    bytes[66] = 1; // indices: 0 1 2 at pool byte 64
    bytes[68] = 2;
    return bytes;
}

const char* skin_head =
    R"(<skeletons><skeleton id="rig" nodes="a b"><joint id="a" parent=""/><joint id="b" parent="a"/></skeleton><skin id="sk" skeleton="rig" maxInfluences="4"><bind node="a" mode="linear"/></skin></skeletons>)";
} // namespace

int main() {
    // ---- structure, versions, ids, references (§1–§4) ---------------------------------
    require(accepts(good), "minimal conforming document");
    require(g3d::parse(good).version == "1.0", "version captured");
    require(rejects(R"(<g3d version="2.0"><scene><node id="root"/></scene></g3d>)"), "unsupported version");
    require(rejects(R"(<g3d><scene><node id="root"/></scene></g3d>)"), "missing version");
    require(rejects(R"(<g3d version="1.0"><metadata/></g3d>)"), "missing scene");
    require(rejects(R"(<g3d version="1.0"><scene></g3d>)"), "unclosed scene");
    require(rejects(R"(<g3d version="1.0"><scene/></g3d>)"), "scene with no node");
    require(rejects(make_doc("", "", "", R"(<node id="root"><mesh ref="ghost"/></node>)")), "unresolved primitive");
    require(rejects(R"(<g3d version="1.0"><mesh><geometry id="g"/></mesh><materials><material id="m"/></materials><scene><node id="root"/></scene></g3d>)"),
                "a primitive requires a material");
    require(rejects(R"(<g3d version="1.0"><scene><node id="root"/></scene><scene><node id="other"/></scene></g3d>)"), "duplicate scene section");
    require(rejects(R"(<g3d version="1.0"><materials/><mesh/><scene><node id="root"/></scene></g3d>)"), "sections out of order");
    require(rejects(R"(<g3d version="1.0"><mesh/><scene><node id="root"/></scene><bogus/>)"), "unknown top-level section");
    require(rejects(R"(<g3d version="1.0"><scene><node id="root"/><node id="other"/></scene></g3d>)"), "two root nodes");
    require(rejects(R"(<g3d version="1.0"><scene><node id="1bad"/></scene></g3d>)"), "an id may not start with a digit");
    require(rejects(R"(<g3d version="1.0"><assets><asset id="x" type="texture" src="a.png"/><asset id="x" type="texture" src="b.png"/></assets><scene><node id="root"/></scene></g3d>)"),
                "duplicate asset id");
    require(rejects(geometry_doc(R"(<geometry id="g2"/><geometry id="g2"/>)")), "duplicate geometry id");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2"/>)")), "a primitive requires a geometry");
    require(accepts(R"(<g3d version="1.0"><mesh><geometry id="body"><positions count="3">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices></geometry><primitive id="body" geometry="body" material="body"/></mesh><materials><material id="body"/></materials><scene><node id="body"><mesh ref="body"/></node></scene></g3d>)"),
                "the same id in different categories resolves per category");

    // ---- §6 numbers -------------------------------------------------------------------
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="+3">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")), "a '+' prefix is not a number");
    require(rejects(make_doc("", "", "", R"(<node id="root" translation="0 0"/>)")), "translation must have three components");
    require(rejects(make_doc("", "", "", R"(<node id="root" rotation="0 0 0 0"/>)")), "a rotation quaternion must be normalised");
    require(rejects(make_doc("", "", "", R"(<node id="root" scale="1 0 1"/>)")), "scale components must be non-zero");
    require(accepts(make_doc("", "", "", R"(<node id="root" rotation="0 0.70710678 0 0.70710678" scale="1 -1 1" translation="0 0 0"/>)")),
                "a mirrored scale and a unit quaternion are valid");

    // ---- §3 extensions, §5 paths and strict XML structure ------------------------------
    require(rejects(R"(<g3d version="1.0" bogus="1"><scene><node id="root"/></scene></g3d>)"),
                "an unknown root attribute is an error");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3" colour="1">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")),
                "an unknown attribute on a nested element is an error");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3" componenttype="float32">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")),
                "a misspelled componentType is caught as an unknown attribute");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices><bogus/></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")),
                "an unknown nested element is an error");
    require(rejects(material_doc(R"(<metallic value="0"/>)")), "an element in the wrong parent is an error");
    require(rejects(R"(<g3d version="1.0" version="1.0"><scene><node id="root"/></scene></g3d>)"),
                "a duplicate attribute is malformed XML");
    require(rejects(R"(<g3d version="1.0"><scene><node id="root"></scene></g3d>)"),
                "mismatched closing tags are malformed XML");
    require(rejects(R"(<!DOCTYPE g3d [<!ENTITY xxe SYSTEM "file:///etc/passwd">]><g3d version="1.0"><scene><node id="root"/></scene></g3d>)"),
                "DOCTYPE and external entities are prohibited");
    require(rejects(R"(<g3d version="1.0"><metadata><title>&xxe;</title></metadata><scene><node id="root"/></scene></g3d>)"),
                "an unknown entity is rejected without resolution");
    require(accepts(R"(<g3d version="1.0" xmlns:g3dx="https://example.org/g3d/ext" extensionsUsed="g3dx"><scene><node id="root"><g3dx:rig><g3dx:j/></g3dx:rig></node></scene></g3d>)"),
                "an optional extension in extensionsUsed is ignored with its subtree");
    require(accepts(R"(<g3d version="1.0" xmlns:g3dx="urn:x" extensionsUsed="g3dx"><scene><node id="root" g3dx:tag="1"/></scene></g3d>)"),
                "an optional extension attribute is ignored");
    require(rejects(R"(<g3d version="1.0" extensionsUsed="g3dx"><scene><node id="root"><g3dx:extra/></node></scene></g3d>)"),
                "an extension prefix needs an xmlns declaration");
    require(rejects(R"(<g3d version="1.0" xmlns:g3dx="urn:x"><scene><node id="root"><g3dx:extra/></node></scene></g3d>)"),
                "an extension prefix must be listed in extensionsUsed");
    require(rejects(R"(<g3d version="1.0" extensionsUsed="g3dx"><scene><node id="root" g3dx:tag="1"/></scene></g3d>)"),
                "an extension attribute prefix must be declared with xmlns");
    require(rejects(R"(<g3d version="1.0" xmlns:g3dx="urn:x" extensionsUsed="g3dx" extensionsRequired="g3dx"><scene><node id="root"/></scene></g3d>)"),
                "an unimplemented required extension is rejected");
    require(rejects(R"(<g3d version="1.0" xmlns:g3dx="urn:x" extensionsUsed="g3dy" extensionsRequired="g3dx"><scene><node id="root"/></scene></g3d>)"),
                "every extensionsRequired entry must also be in extensionsUsed");
    require(rejects(R"(<g3d version="1.0" xmlns="urn:x"><scene><node id="root"/></scene></g3d>)"),
                "a default namespace is not part of v1.0");
    require(rejects(make_doc(R"(<assets><asset id="t" type="texture" src="../secret.ktx2"/></assets>)")),
                "asset src may not contain a '..' component");
    require(rejects(make_doc(R"(<assets><asset id="t" type="texture" src="/etc/passwd.ktx2"/></assets>)")),
                "asset src may not be absolute");
    require(rejects(make_doc(R"(<assets><asset id="t" type="texture" src="https://example.org/a.ktx2"/></assets>)")),
                "asset src may not be a URL");
    require(rejects(make_doc(R"(<assets><asset id="t" type="texture" src="a\b.ktx2"/></assets>)")),
                "asset src may not use backslashes");
    require(rejects(make_doc("", R"(<pool src="../pool.bin" byteLength="16"/>)")),
                "pool src follows the same path policy");
    require(rejects(make_doc(R"(<metadata><license src="../LICENSE"/></metadata>)")),
                "license src follows the same path policy");
    require(rejects(R"(<g3d version="1.0"><assets src="../assets.g3d"/><scene><node id="root"/></scene></g3d>)"),
                "an external section src follows the same path policy");
    require(accepts(make_doc(R"(<assets><asset id="t" type="texture" src="/private/app/t.ktx2" relativePath="false"/></assets>)")),
                "relativePath=false declares an application-private location");
    {
        std::string deep = R"(<g3d version="1.0"><scene><node id="n0">)";
        for (int d = 1; d <= 70; ++d) deep += "<node id=\"n" + std::to_string(d) + "\">";
        for (int d = 0; d <= 70; ++d) deep += "</node>";
        deep += "</scene></g3d>";
        require(rejects(deep), "XML nesting depth is capped at 64");
    }

    // ---- §8 assets, variants and slots ------------------------------------------------
    require(accepts(make_doc(variant_set)), "one default variant per set");
    require(rejects(make_doc(R"(<assets><asset id="t" type="texture" src="a.ktx2" width="512"/></assets>)")),
                "the KTX2 header owns the dimensions");
    require(rejects(make_doc(R"(<assets><asset id="t" type="texture" src="a.ktx2" kind="3d"/></assets>)")),
                "asset kind must be 2d, cube or 2dArray");
    require(rejects(make_doc(R"(<assets><textureSet id="s"><image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="*"/>
                               <image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_UNORM" when="*"/></textureSet>
                               <asset id="t" type="texture" src="a.ktx2"/></assets>)")),
                "a textureSet needs exactly one default");
    require(rejects(make_doc(R"(<assets><textureSet id="s"><image assetId="t" vkFormat="R8G8B8A8_SRGB" when="*" default="true"/></textureSet>
                               <asset id="t" type="texture" src="a.ktx2"/></assets>)")),
                "vkFormat must be a VK_FORMAT_ token");
    require(rejects(make_doc(R"(<assets><textureSet id="s"><image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="astc_ldc" default="true"/></textureSet>
                               <asset id="t" type="texture" src="a.ktx2"/></assets>)")),
                "when must be in the capability grammar");
    require(rejects(make_doc(R"(<assets><textureSet id="s"><image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="formatSupported(" default="true"/></textureSet>
                               <asset id="t" type="texture" src="a.ktx2"/></assets>)")),
                "an unclosed when call is not a condition");
    require(accepts(make_doc(R"(<assets><textureSet id="s">
                               <image assetId="t" vkFormat="VK_FORMAT_ASTC_4x4_SRGB_BLOCK" when="formatSupported(ASTC_4x4_SRGB) and apiLevel >= 26" prefer="30"/>
                               <image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_UNORM" when='not hasExtension("VK_KHR_swapchain") or *' default="true"/>
                               </textureSet><asset id="t" type="texture" src="a.ktx2"/></assets>)")),
                "the when DSL parses its documented forms");
    require(rejects(material_doc(R"(<pbr><baseColor><texture assetId="s" texCoord="0" layer="1"/></baseColor></pbr>)", "", variant_set)),
                "layer requires a 2dArray image");
    require(accepts(material_doc(R"(<pbr><emissive r="0" g="0" b="0"><texture assetId="s" texCoord="0" layer="1"/></emissive></pbr>)", "", array_set)),
                "layer reads a slice of a 2dArray");
    require(rejects(material_doc(R"(<pbr><normal><texture assetId="s" colorspace="linear"/></normal></pbr>)", "", variant_set)),
                "a linear slot must not resolve to an SRGB format");
    require(rejects(material_doc(R"(<pbr><baseColor><texture assetId="s" colorspace="p3"/></baseColor></pbr>)", "", variant_set)),
                "colorspace must be srgb or linear");
    require(rejects(material_doc(R"(<pbr><baseColor><texture assetId="s" texCoord="2"/></baseColor></pbr>)", "", variant_set)),
                "texCoord may only address uv0 and uv1");
    require(warns(make_doc(R"(<assets><asset id="t" type="texture" src="a.png"/></assets>)")),
                "a non-KTX2 asset and an orphan asset are warnings, not errors");

    // ---- §12 channel selection grammar ------------------------------------------------
    const auto occlusion = [&](const std::string& attrs) {
        return material_doc("<pbr><occlusion strength=\"0.8\"><texture assetId=\"s\" texCoord=\"0\" " + attrs +
                            "/></occlusion></pbr>", "", variant_set);
    };
    const auto metallic_roughness = [&](const std::string& attrs) {
        return material_doc("<pbr><metallicRoughness><texture assetId=\"s\" texCoord=\"0\" " + attrs +
                            "/></metallicRoughness></pbr>", "", variant_set);
    };
    require(accepts(occlusion(R"(channel="r")")), "occlusion may select the r channel");
    require(accepts(occlusion(R"(channel="g")")), "occlusion may select the g channel");
    require(accepts(occlusion(R"(channel="b")")), "occlusion may select the b channel");
    require(accepts(occlusion(R"(channel="a")")), "occlusion may select the a channel");
    require(accepts(occlusion("")), "occlusion defaults to r when channel is omitted");
    require(rejects(occlusion(R"(channel="roughness")")), "occlusion channel takes a physical letter, not a role");
    require(rejects(occlusion(R"(channel="R")")), "channel letters are lowercase");
    require(rejects(occlusion(R"(channelG="roughness")")),
                "semantic channel roles belong to metallicRoughness, not occlusion");
    require(accepts(metallic_roughness("")), "metallicRoughness defaults to G=roughness and B=metallic");
    require(accepts(metallic_roughness(R"(channelG="roughness" channelB="metallic")")),
                "the default ORM channel mapping may be written explicitly");
    require(accepts(metallic_roughness(R"(channelG="metallic" channelB="roughness")")),
                "the metallicRoughness mapping may swap G and B");
    require(accepts(metallic_roughness(R"(channelA="metallic")")),
                "metallic may live in alpha while roughness keeps its default G channel");
    require(accepts(metallic_roughness(R"(channelA="roughness")")),
                "roughness may live in alpha while metallic keeps its default B channel");
    require(rejects(metallic_roughness(R"(channel="r")")),
                "channel is a scalar-slot selector, not a metallicRoughness role mapping");
    require(rejects(metallic_roughness(R"(channelG="r")")), "channelG takes a semantic role, not a letter");
    require(rejects(metallic_roughness(R"(channelG="occlusion")")),
                "only roughness and metallic are metallicRoughness roles");
    require(rejects(metallic_roughness(R"(channelG="roughness" channelB="roughness")")),
                "a semantic role may not be assigned to two channels");
    require(rejects(metallic_roughness(R"(channelG="metallic")")),
                "leaving G occupied without a roughness channel is rejected");
    require(rejects(metallic_roughness(R"(channelB="roughness")")),
                "leaving B occupied without a metallic channel is rejected");
    require(rejects(material_doc(R"(<pbr><baseColor><texture assetId="s" channel="r"/></baseColor></pbr>)", "", variant_set)),
                "channel is only valid on occlusion textures");
    require(rejects(material_doc(R"(<pbr><normal><texture assetId="s" channelG="roughness"/></normal></pbr>)", "", variant_set)),
                "channelG/channelB/channelA are only valid on metallicRoughness textures");
    {
        const auto parsed = g3d::parse(metallic_roughness(R"(channelG="metallic" channelB="roughness")"));
        require(parsed.valid() && parsed.materials.size() == 1 && parsed.materials[0].slots.size() == 1,
                "channel selection parses into a material slot");
        if (parsed.valid() && !parsed.materials.empty() && !parsed.materials[0].slots.empty()) {
            const auto& slot = parsed.materials[0].slots[0];
            require(slot.has_channel_g && slot.channel_g == "metallic" &&
                    slot.has_channel_b && slot.channel_b == "roughness" && !slot.has_channel_a,
                    "channel selection values are preserved on the texture slot");
        }
    }

    // ---- §10 streams ------------------------------------------------------------------
    require(rejects(R"(<g3d version="1.0"><mesh><geometry id="g"><positions count="3">0 0 0 1 0 0 0 1 0</positions></geometry><primitive id="p" geometry="g" material="m"/></mesh><materials><material id="m"/></materials><scene><node id="root"/></scene></g3d>)"),
                "a geometry needs an indices stream");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1</positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")), "ASCII values must be count × components");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0 5</positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")), "surplus ASCII values are an error");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3"></positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")), "a stream has neither a view nor values");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="2">0 0 0 1 0 0</positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")), "positions.count must be at least 3");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0</positions><normals count="4">0 1 0 0 1 0 0 1 0 0 1 0</normals><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")), "every vertex stream shares positions.count");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0</positions><indices count="4">0 1 2 3</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")), "indices.count must be a multiple of 3");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3" componentType="float64">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")), "float64 is not a v1.0 componentType");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3" componentType="int32">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")), "int32 has no v1.0 use");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3" componentType="int16">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")), "positions may not be signed integers");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3" componentType="uint16">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")), "a quantized ASCII stream is not a thing");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices><normals count="3" normalized="true">0 1 0 0 1 0 0 1 0</normals></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")), "normalized without componentType");

    // ---- §11 morph --------------------------------------------------------------------
    require(accepts(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices>
                                   <morph count="1"><target id="smile"/><targetPositions count="3">0 0 0 0 0 0 0 0 0</targetPositions></morph></geometry>
                                   <primitive id="p2" geometry="g2" material="m" morphWeights="0"/>)")),
                "a one-target dense morph is valid");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices>
                                   <morph count="2"><target id="a"/><targetPositions count="3">0 0 0 0 0 0 0 0 0</targetPositions></morph></geometry>
                                   <primitive id="p2" geometry="g2" material="m"/>)")), "morph count must match its targets");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices>
                                   <morph count="1"><target id="a"/><targetPositions count="4">0 0 0 0</targetPositions></morph></geometry>
                                   <primitive id="p2" geometry="g2" material="m"/>)")), "dense morph storage is count × positions");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices>
                                   <morph count="1"><target id="a"/></morph></geometry>
                                   <primitive id="p2" geometry="g2" material="m"/>)")), "a morph needs targetPositions");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices>
                                   <morph count="9"><target id="a"/><targetPositions count="27">0 0 0</targetPositions></morph></geometry>
                                   <primitive id="p2" geometry="g2" material="m"/>)")), "morph count is capped at 8");

    // ---- pool addressing (BINARY.md §3–§7) --------------------------------------------
    require(accepts(pooled(R"(<positions count="3" view="v" componentType="float32"/><indices count="3" view="vi" componentType="uint16" topology="triangles"/>)")),
                "a pool-addressed triangle is valid");
    require(rejects(pooled(R"(<positions count="3" view="v" byteOffset="0"/><indices count="3" view="vi" componentType="uint16"/>)")),
                "a pooled stream requires componentType");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="float32">0 0 0 1 0 0 0 1 0</positions><indices count="3" view="vi" componentType="uint16"/>)")),
                "a stream may not be a view and text at once");
    require(rejects(pooled(R"(<positions view="v" componentType="float32"/><indices view="vi" componentType="uint16"/>)")),
                "a stream requires count");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="int32"/><indices count="3" view="vi" componentType="uint16"/>)")),
                "int32 is rejected for pooled streams too");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="float32" byteOffset="4"/><indices count="3" view="vi" componentType="uint16"/>)")),
                "a pooled stream must fit its view");
    require(rejects(pooled(R"(<positions count="3" componentType="float32" byteOffset="4">0 0 0 1 0 0 0 1 0</positions><indices count="3">0 1 2</indices>)",
                           R"(<buffer id="b" byteOffset="0" byteLength="65536"/>)",
                           R"(<bufferView id="v" buffer="b" byteOffset="0" byteLength="36"/>)")),
                "byteOffset means nothing in ASCII mode");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="uint16"/><indices count="3" view="vi" componentType="uint16"/>)")),
                "uint16 positions require quantization");
    require(accepts(pooled(R"(<positions count="3" view="v" componentType="uint16"><quantization offset="-1 -1 -1" scale="2 2 2" min="-1 -1 -1" max="1 1 1"/></positions><indices count="3" view="vi" componentType="uint16"/>)")),
                "a consistent quantization box is valid");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="uint16"><quantization offset="-1 -1 -1" scale="2 2 2" min="-1 -1 -1" max="2 2 2"/></positions><indices count="3" view="vi" componentType="uint16"/>)")),
                "quantization max must equal offset + scale");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="uint16"><quantization offset="-1 -1 -1" scale="2 2 2"/></positions><indices count="3" view="vi" componentType="uint16"/>)")),
                "quantization needs the box as well as the map");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="int16"><quantization offset="-1 -1 -1" scale="2 2 2" min="-1 -1 -1" max="1 1 1"/></positions><indices count="3" view="vi" componentType="uint16"/>)")),
                "a quantized stream may not be signed");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="float32"/><indices count="3" view="vi" componentType="uint16"/>)",
                           R"(<buffer id="b" byteOffset="3" byteLength="65536" align="4"/>)")),
                "a buffer offset must satisfy its own align");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="float32"/><indices count="3" view="vi" componentType="uint16"/>)",
                           R"(<buffer id="b" byteOffset="0" byteLength="65536" align="200"/>)")),
                "buffer align must be a power of two");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="float32"/><indices count="3" view="vi" componentType="uint16"/>)",
                           R"(<buffer id="b" byteOffset="0" byteLength="32"/>)")),
                "a view must fit its buffer");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="float32"/><indices count="3" view="vi" componentType="uint16"/>)",
                           R"(<buffer id="b" byteOffset="0" byteLength="65536"/>)",
                           R"(<bufferView id="v" buffer="b" byteOffset="2" byteLength="36"/><bufferView id="vi" buffer="b" byteOffset="64" byteLength="6"/>)")),
                "a view offset must be a multiple of 4");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="float32"/><indices count="3" view="vi" componentType="uint16"/>)",
                           R"(<buffer id="b" byteOffset="4" byteLength="65536"/>)",
                           R"(<bufferView id="v" buffer="b" byteOffset="2" byteLength="36"/><bufferView id="vi" buffer="b" byteOffset="20" byteLength="6"/>)")),
                "view alignment is measured from the pool start, not the buffer");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="float32"/><indices count="3" view="vi" componentType="uint16"/>)",
                           R"(<buffer id="b" byteOffset="0" byteLength="65536"/>)",
                           R"(<bufferView id="v" buffer="b" byteOffset="4" byteLength="36" target="elementArrayBuffer"/><bufferView id="vi" buffer="b" byteOffset="64" byteLength="6"/>)")),
                "elementArrayBuffer needs a 16-byte aligned offset");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="float32"/><indices count="3" view="vi" componentType="uint16"/>)",
                           R"(<buffer id="b" byteOffset="0" byteLength="65536"/>)",
                           R"(<bufferView id="v" buffer="b" byteOffset="0" byteLength="36" target="drawIndirect"/><bufferView id="vi" buffer="b" byteOffset="64" byteLength="6"/>)")),
                "bufferView target must be arrayBuffer or elementArrayBuffer");
    require(rejects(pooled(R"(<positions count="3" view="v" componentType="float32"/><normals count="3" view="v" byteOffset="12" componentType="int8" normalized="true"/><indices count="3" view="vi" componentType="uint16"/>)",
                           R"(<buffer id="b" byteOffset="0" byteLength="65536"/>)",
                           R"(<bufferView id="v" buffer="b" byteOffset="0" byteLength="48" byteStride="6"/><bufferView id="vi" buffer="b" byteOffset="64" byteLength="6"/>)")),
                "byteStride must be a multiple of 4");
    require(accepts(pooled(R"(<positions count="3" view="v" byteOffset="0" componentType="float32"/><uv0 count="3" view="v" byteOffset="12" componentType="uint16" normalized="true"/><indices count="3" view="vi" componentType="uint16"/>)",
                           R"(<buffer id="b" byteOffset="0" byteLength="65536"/>)",
                           R"(<bufferView id="v" buffer="b" byteOffset="0" byteLength="60" byteStride="20"/><bufferView id="vi" buffer="b" byteOffset="64" byteLength="6" target="elementArrayBuffer"/>)")),
                "an interleaved view is laid out with byteStride");
    require(warns(pooled(R"(<positions count="3" view="v" byteOffset="1" componentType="float32"/><indices count="3" view="vi" componentType="uint16"/>)",
                         R"(<buffer id="b" byteOffset="0" byteLength="65536"/>)",
                         R"(<bufferView id="v" buffer="b" byteOffset="0" byteLength="48"/><bufferView id="vi" buffer="b" byteOffset="64" byteLength="6"/>)")),
                "a component boundary inside a stride is a warning");

    // ---- pool bytes (BINARY.md §2–§10) ------------------------------------------------
    {
        const auto path = pool_case("bytes_valid",
            pool_doc("bytes_valid.bin", 80, small_buffer, small_views, small_geometry),
            small_pool_bytes());
        const auto loaded = g3d::load(path);
        require(loaded.valid(), "a pool whose exact-size file satisfies stream semantics loads");
        if (!loaded.valid()) for (const auto& d : loaded.diagnostics) std::printf("    %s\n", d.message.c_str());
    }
    {
        const auto path = write_pool_doc("missing_pool",
            pool_doc("definitely_absent_pool.bin", 80, small_buffer, small_views, small_geometry));
        require(load_rejects(path, "cannot open pool file"), "a missing pool file is rejected");
    }
    {
        auto bytes = small_pool_bytes();
        bytes.resize(79);
        auto path = pool_case("truncated_pool",
            pool_doc("truncated_pool.bin", 80, small_buffer, small_views, small_geometry), bytes);
        require(load_rejects(path, "79 bytes"), "a truncated pool is rejected against @byteLength");
        bytes.push_back(0);
        bytes.push_back(0);
        path = pool_case("oversized_pool",
            pool_doc("oversized_pool.bin", 80, small_buffer, small_views, small_geometry), bytes);
        require(load_rejects(path, "81 bytes"), "extra bytes beyond @byteLength are rejected");
    }
    {
        auto bytes = small_pool_bytes();
        bytes[64] = 3;
        const auto path = pool_case("bad_index",
            pool_doc("bad_index.bin", 80, small_buffer, small_views, small_geometry), bytes);
        require(load_rejects(path, "outside [0, positions.count=3)"),
                "an out-of-range triangle index is rejected");
    }
    {
        auto bytes = small_pool_bytes();
        bytes[0] = 0x00;
        bytes[1] = 0x00;
        bytes[2] = 0xc0;
        bytes[3] = 0x7f; // quiet NaN in positions[0].x
        const auto path = pool_case("nonfinite_position",
            pool_doc("nonfinite_position.bin", 80, small_buffer, small_views, small_geometry), bytes);
        require(load_rejects(path, "not finite"), "non-finite decoded floats are rejected");
    }
    {
        auto bytes = small_pool_bytes();
        bytes[40] = 1;
        const auto path = pool_case("nonzero_padding",
            pool_doc("nonzero_padding.bin", 80, small_buffer, small_views, small_geometry), bytes);
        require(load_rejects(path, "non-zero padding"), "non-zero padding between views is rejected");
    }
    {
        const char* views =
            R"(<bufferView id="vn" buffer="b" byteOffset="0" byteLength="12" byteStride="4"/>
               <bufferView id="v" buffer="b" byteOffset="16" byteLength="36"/>
               <bufferView id="vi" buffer="b" byteOffset="64" byteLength="6" target="elementArrayBuffer"/>)";
        const char* geometry =
            R"(<geometry id="g"><positions count="3" view="v" componentType="float32"/><normals count="3" view="vn" componentType="int8" normalized="true"/><indices count="3" view="vi" componentType="uint16"/></geometry><primitive id="p" geometry="g" material="m"/>)";
        std::vector<uint8_t> bytes(80, 0);
        bytes[0] = 127;
        bytes[4] = 127;
        bytes[8] = 127;
        bytes[66] = 1;
        bytes[68] = 2;
        auto path = pool_case("interleaved_valid",
            pool_doc("interleaved_valid.bin", 80, small_buffer, views, geometry), bytes);
        require(g3d::load(path).valid(), "an interleaved stream exactly filling its stride loads");
        bytes[3] = 1;
        path = pool_case("interleaved_padding",
            pool_doc("interleaved_padding.bin", 80, small_buffer, views, geometry), bytes);
        require(load_rejects(path, "non-zero padding"),
                "non-zero padding inside an interleaved stride is rejected");
    }
    {
        const auto path = write_pool_doc("overflow_offset",
            pool_doc("overflow_offset.bin", 80,
                     R"(<buffer id="b" byteOffset="9000000000000000000" byteLength="1000000000000000000" align="1"/>)",
                     small_views, small_geometry));
        require(load_rejects(path, "overflow"), "offset arithmetic overflow is rejected before byte access");
    }
    {
        const auto path = write_pool_doc("missing_buffer_ref",
            pool_doc("missing_buffer_ref.bin", 80, small_buffer,
                     R"(<bufferView id="v" buffer="ghost" byteOffset="0" byteLength="36"/>
                        <bufferView id="vi" buffer="b" byteOffset="64" byteLength="6" target="elementArrayBuffer"/>)",
                     small_geometry));
        require(load_rejects(path, "unknown buffer id: ghost"), "a view referencing a missing buffer is rejected");
    }
    {
        const auto path = write_pool_doc("buffer_beyond_pool",
            pool_doc("buffer_beyond_pool.bin", 80,
                     R"(<buffer id="b" byteOffset="64" byteLength="32" align="16"/>)",
                     small_views, small_geometry));
        require(load_rejects(path, "beyond pool/@byteLength=80"),
                "a buffer extending beyond the pool length is rejected");
    }
    {
        const char* views =
            R"(<bufferView id="vn" buffer="b" byteOffset="0" byteLength="9"/>
               <bufferView id="vt" buffer="b" byteOffset="12" byteLength="12"/>
               <bufferView id="v" buffer="b" byteOffset="24" byteLength="36"/>
               <bufferView id="vi" buffer="b" byteOffset="64" byteLength="6" target="elementArrayBuffer"/>)";
        const char* geometry =
            R"(<geometry id="g"><positions count="3" view="v" componentType="float32"/><normals count="3" view="vn" componentType="int8" normalized="true"/><tangents count="3" view="vt" componentType="int8" normalized="true"/><indices count="3" view="vi" componentType="uint16"/></geometry><primitive id="p" geometry="g" material="m"/>)";
        std::vector<uint8_t> bytes(80, 0);
        bytes[0] = 127; bytes[3] = 127; bytes[6] = 127;
        bytes[12] = 127; bytes[15] = 127;
        bytes[16] = 127; bytes[19] = 127;
        bytes[20] = 127; bytes[23] = 127;
        bytes[66] = 1; bytes[68] = 2;
        auto path = pool_case("attrs_valid",
            pool_doc("attrs_valid.bin", 80, small_buffer, views, geometry), bytes);
        require(g3d::load(path).valid(), "unit normals and tangent w=1 load from the pool");
        bytes[3] = 64;
        path = pool_case("bad_normal",
            pool_doc("bad_normal.bin", 80, small_buffer, views, geometry), bytes);
        require(load_rejects(path, "not unit length"), "a non-unit normal is rejected");
        bytes = std::vector<uint8_t>(80, 0);
        bytes[0] = 127; bytes[3] = 127; bytes[6] = 127;
        bytes[12] = 127; bytes[15] = 126;
        bytes[16] = 127; bytes[19] = 127;
        bytes[20] = 127; bytes[23] = 127;
        bytes[66] = 1; bytes[68] = 2;
        path = pool_case("bad_tangent_w",
            pool_doc("bad_tangent_w.bin", 80, small_buffer, views, geometry), bytes);
        require(load_rejects(path, "must be exactly -1 or +1"), "a tangent w other than -1/+1 is rejected");
    }
    {
        const char* views =
            R"(<bufferView id="v" buffer="b" byteOffset="0" byteLength="18"/>
               <bufferView id="vi" buffer="b" byteOffset="32" byteLength="6" target="elementArrayBuffer"/>)";
        const std::string quantized =
            R"(<geometry id="g"><positions count="3" view="v" componentType="uint16"><quantization offset="-1 -1 -1" scale="2 2 2" min="-1 -1 -1" max="1 1 1"/></positions><indices count="3" view="vi" componentType="uint16"/></geometry><primitive id="p" geometry="g" material="m"/>)";
        const char* buffer = R"(<buffer id="b" byteOffset="0" byteLength="48" align="16"/>)";
        std::vector<uint8_t> bytes(48, 0);
        bytes[34] = 1; bytes[36] = 2;
        auto path = pool_case("quantized_valid",
            pool_doc("quantized_valid.bin", 48, buffer, views, quantized), bytes);
        require(g3d::load(path).valid(), "a quantized positions stream decodes inside its declared box");
        const std::string inverted =
            R"(<geometry id="g"><positions count="3" view="v" componentType="uint16"><quantization offset="0 0 0" scale="-2 -2 -2" min="0 0 0" max="-2 -2 -2"/></positions><indices count="3" view="vi" componentType="uint16"/></geometry><primitive id="p" geometry="g" material="m"/>)";
        path = pool_case("quantized_range",
            pool_doc("quantized_range.bin", 48, buffer, views, inverted), bytes);
        require(load_rejects(path, "decodes outside"), "a decoded quantized value outside [min,max] is rejected");
    }
    {
        const char* buffer = R"(<buffer id="b" byteOffset="0" byteLength="112" align="16"/>)";
        const char* views =
            R"(<bufferView id="v" buffer="b" byteOffset="0" byteLength="36"/>
               <bufferView id="vj" buffer="b" byteOffset="48" byteLength="12"/>
               <bufferView id="vw" buffer="b" byteOffset="64" byteLength="24"/>
               <bufferView id="vi" buffer="b" byteOffset="96" byteLength="6" target="elementArrayBuffer"/>)";
        const char* geometry =
            R"(<geometry id="g"><positions count="3" view="v" componentType="float32"/><joints0 count="3" view="vj" componentType="uint8"/><weights0 count="3" view="vw" componentType="uint16" normalized="true"/><indices count="3" view="vi" componentType="uint16"/></geometry><primitive id="p" geometry="g" material="m" skin="sk"/>)";
        const char* scene = R"(<node id="root"><node id="a"/><node id="b"/></node>)";
        std::vector<uint8_t> bytes(112, 0);
        for (int v = 0; v < 3; ++v) {
            for (int c = 0; c < 4; ++c) bytes[48 + v * 4 + c] = 1;
            bytes[64 + v * 8] = 0xff;
            bytes[64 + v * 8 + 1] = 0xff;
        }
        bytes[98] = 1; bytes[100] = 2;
        auto path = pool_case("skin_valid",
            pool_doc("skin_valid.bin", 112, buffer, views, geometry, skin_head, "", scene), bytes);
        require(g3d::load(path).valid(), "unit weights over an in-range repeated joint load");
        auto bad = bytes;
        bad[64] = 0x00; bad[65] = 0x80;
        path = pool_case("bad_weight_sum",
            pool_doc("bad_weight_sum.bin", 112, buffer, views, geometry, skin_head, "", scene), bad);
        require(load_rejects(path, "sums to"), "weights0 that do not sum to 1 are rejected");
        bad = bytes;
        bad[48] = 0; bad[49] = 2; bad[50] = 2; bad[51] = 2;
        path = pool_case("bad_weight_tail",
            pool_doc("bad_weight_tail.bin", 112, buffer, views, geometry, skin_head, "", scene), bad);
        require(load_rejects(path, "repeats joint"), "zero-weight joint padding must repeat the active joint");
        bad = bytes;
        for (int c = 0; c < 4; ++c) bad[48 + c] = 2;
        path = pool_case("bad_joint_range",
            pool_doc("bad_joint_range.bin", 112, buffer, views, geometry, skin_head, "", scene), bad);
        require(load_rejects(path, "must be below the 2 joints"), "a joints0 index outside the skeleton is rejected");
    }
#ifdef G3D_FIXTURES_DIR
    require(g3d::load(std::filesystem::path(G3D_FIXTURES_DIR) / "valid_pool.g3d").valid(),
            "the repository positive pool fixture loads");
#endif

    // ---- §9 skeletons -----------------------------------------------------------------
    require(accepts(make_doc(rig, "", "", R"(<node id="root"><node id="a"/><node id="b"/></node>)")),
                "a two-joint skeleton with identity bind matrices is valid");
    require(rejects(make_doc(R"(<skeletons><skeleton id="rig" nodes="a"><joint id="a" parent=""/><joint id="b" parent="a"/></skeleton></skeletons>)",
                             "", "", R"(<node id="root"><node id="a"/><node id="b"/></node>)")),
                "every joint must be addressable through nodes");
    require(rejects(make_doc(R"(<skeletons><skeleton id="rig" nodes="a ghost"><joint id="a" parent=""/></skeleton></skeletons>)",
                             "", "", R"(<node id="root"><node id="a"/></node>)")),
                "nodes may only name declared joints");
    require(rejects(make_doc(R"(<skeletons><skeleton id="rig" nodes="a b"><joint id="a" parent="b"/><joint id="b" parent="a"/></skeleton></skeletons>)",
                             "", "", R"(<node id="root"><node id="a"/><node id="b"/></node>)")),
                "a joint cycle is an error, not a hang");
    require(rejects(make_doc(R"(<skeletons><skeleton id="rig" nodes="a b"><joint id="a" parent=""/><joint id="b" parent=""/></skeleton></skeletons>)",
                             "", "", R"(<node id="root"><node id="a"/><node id="b"/></node>)")),
                "the joint graph is single-root");
    require(rejects(make_doc(R"(<skeletons><skeleton id="rig" nodes="a"><joint id="a" parent=""/></skeleton></skeletons>)",
                             "", "", R"(<node id="root"/>)")),
                "every joint id must name a scene node");
    require(rejects(make_doc(R"(<skeletons><skeleton id="rig" nodes="a b"><joint id="a" parent=""/></skeleton></skeletons>)",
                             "", "", R"(<node id="root"><node id="a"/><node id="b"/></node>)")),
                "skeleton/@nodes names joints, not scene nodes");
    require(rejects(make_doc(R"(<skeletons><skeleton id="s1" nodes="a"><joint id="a" parent=""/></skeleton>
                               <skeleton id="s2" nodes="a"><joint id="a" parent=""/></skeleton></skeletons>)",
                             "", "", R"(<node id="root"><node id="a"/></node>)")),
                "joint ids are unique across the document, not per skeleton");
    require(rejects(make_doc(R"(<skeletons><skeleton id="s1" nodes="a"><joint id="a" parent=""/></skeleton>
                               <skeleton id="s2" nodes="b"><joint id="b" parent="a"/></skeleton></skeletons>)",
                             "", "", R"(<node id="root"><node id="a"/><node id="b"/></node>)")),
                "a joint parent belongs to the same skeleton");
    require(rejects(make_doc(R"(<skeletons><skeleton id="rig" nodes="a"><joint id="a" parent=""/>
                               <inverseBindMatrices count="1">1 0 0 0</inverseBindMatrices></skeleton></skeletons>)",
                             "", "", R"(<node id="root"><node id="a"/></node>)")),
                "one 4x4 matrix per joint");
    require(rejects(make_doc(R"(<skeletons><skeleton id="rig" nodes="a"><joint id="a" parent=""/>
                               <inverseBindMatrices count="1" componentType="int16">1 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1</inverseBindMatrices></skeleton></skeletons>)",
                             "", "", R"(<node id="root"><node id="a"/></node>)")),
                "inverse bind matrices are float32");
    require(rejects(make_doc(R"(<skeletons><skeleton id="rig" nodes="a"><joint id="a" parent=""/></skeleton>
                               <skin id="sk" skeleton="rig" maxInfluences="8"/></skeletons>)",
                             "", "", R"(<node id="root"><node id="a"/></node>)")),
                "maxInfluences is 1, 2 or 4 in v1.0");
    require(rejects(make_doc(R"(<skeletons><skeleton id="rig" nodes="a"><joint id="a" parent=""/></skeleton>
                               <skin id="sk" skeleton="rig"><bind node="a" mode="dualQuaternion"/></skin></skeletons>)",
                             "", "", R"(<node id="root"><node id="a"/></node>)")),
                "dualQuaternion is an extension, not a v1.0 bind mode");
    require(rejects(make_doc(rig, R"(<primitive id="p2" geometry="g" material="m" skin="sk"/>)")),
                "a skinned primitive needs joints0 and weights0");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0</positions>)" + std::string(skin_streams) +
                                 R"(<indices count="3">0 1 2</indices></geometry><primitive id="p2" geometry="g2" material="m"/>)", rig)),
                "skin streams without a skin");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="3">0 0 0 1 0 0 0 1 0</positions><joints0 count="3" normalized="true">0 0 0 0 0 0 0 0 0 0 0 0</joints0>)" +
                                 std::string(skin_streams) + R"(<indices count="3">0 1 2</indices></geometry><primitive id="p2" geometry="g2" material="m" skin="sk"/>)", rig)),
                "joints0 indices are never normalised");

    // ---- §12 materials ----------------------------------------------------------------
    require(accepts(material_doc(R"(<pbr workflow="metallicRoughness"><baseColor r="1" g="1" b="1" a="1"/></pbr>)")),
                "an explicit workflow with a full base colour is valid");
    require(rejects(material_doc(R"(<pbr workflow="specularGlossiness"/>)")), "specularGlossiness is an extension candidate");
    require(rejects(material_doc(R"(<pbr><metallic value="2"/></pbr>)")), "metallic must be in 0..1");
    require(rejects(material_doc(R"(<pbr><baseColor r="0.5" g="0,5" b="0.5"/></pbr>)")), "a comma is not a decimal separator");
    require(rejects(material_doc(R"(<pbr><emissive r="0" g="0" b="0" strength="-1"/></pbr>)")), "emissive strength must be >= 0");
    require(rejects(material_doc("", R"( alphaMode="mask")")), "alphaMode mask requires alphaCutoff");
    require(rejects(material_doc("", R"( alphaMode="fade")")), "alphaMode must be opaque, mask or blend");
    require(rejects(material_doc("", R"( alphaMode="mask" alphaCutoff="+0.5")")), "alphaCutoff must be a plain number");
    require(accepts(material_doc("", R"( alphaMode="mask" alphaCutoff="0.5" doubleSided="true" premultiplied="false")")),
                "a masked double-sided material is valid");
    require(rejects(material_doc("", R"( doubleSided="yes")")), "a boolean attribute is true/false/1/0");

    // ---- §13 cameras and lights -------------------------------------------------------
    require(accepts(make_doc("", "", R"(<cameras><camera id="c" type="orthographic"><xmag value="2"/><ymag value="1.5"/></camera></cameras>)")),
                "an orthographic camera needs magnification");
    require(rejects(make_doc("", "", R"(<cameras><camera id="c" type="perspective"><yfov value="0.7"/><znear value="1"/><zfar value="0.5"/></camera></cameras>)")),
                "zfar must exceed znear");
    require(rejects(make_doc("", "", R"(<cameras><camera id="c" type="perspective"><yfov value="0.7"/><znear value="0.1"/><zfar value="10"/><xmag value="2"/></camera></cameras>)")),
                "the two projections are exclusive");
    require(rejects(make_doc("", "", R"(<cameras><camera id="c" type="fisheye"><yfov value="0.7"/></camera></cameras>)")),
                "camera type must be perspective or orthographic");
    require(rejects(make_doc("", "", R"(<lights><light id="l" type="directional"><color r="1" g="1" b="1"/><intensity value="1"/><range value="10"/></light></lights>)")),
                "a directional light has no range");
    require(rejects(make_doc("", "", R"(<lights><light id="l" type="point"><color r="1" g="1" b="2"/><intensity value="1"/></light></lights>)")),
                "light colour components are 0..1");
    require(rejects(make_doc("", "", R"(<lights><light id="l" type="point"><color r="1" g="1" b="1"/><intensity value="1"/><outerConeAngle value="0.4"/></light></lights>)")),
                "cone angles belong to a spot light");
    require(rejects(make_doc("", "", R"(<lights><light id="l" type="spot"><color r="1" g="1" b="1"/><intensity value="1"/>
                                        <innerConeAngle value="0.6"/><outerConeAngle value="0.4"/></light></lights>)")),
                "innerConeAngle may not exceed outerConeAngle");

    // ---- §14 animations ---------------------------------------------------------------
    require(accepts(make_doc("", "", R"(<animations><animation id="a" duration="2"><sampler id="sa">
                                       <input count="2">0 2</input><output count="2">0 0 0 1 0 0 0 1</output></sampler>
                                       <channel target="root" property="rotation" sampler="sa" interpolation="step"/></animation></animations>)")),
                "a rotation channel with two keyframes is valid");
    require(rejects(make_doc("", "", R"(<animations><animation id="a"><sampler id="sa"><input count="2">0 2</input>
                                       <output count="2">0 0 0 1 0 0 0 1</output></sampler></animation></animations>)")),
                "an animation requires duration");
    require(rejects(make_doc("", "", R"(<animations><animation id="a" duration="0"><sampler id="sa"><input count="2">0 2</input>
                                       <output count="2">0 0 0 1 0 0 0 1</output></sampler></animation></animations>)")),
                "duration must be positive");
    require(rejects(make_doc("", "", R"(<animations><animation id="a" duration="1"><sampler id="sa"><input count="2">0 2</input>
                                       <output count="3">0 0 0 1 0 0 0 1 0 0 0 1</output></sampler></animation></animations>)")),
                "input and output share a keyframe count");
    require(rejects(make_doc("", "", R"(<animations><animation id="a" duration="1"><sampler id="sa"><input count="2">0 2</input></sampler></animation></animations>)")),
                "a sampler requires both streams");
    require(rejects(make_doc("", "", R"(<animations><animation id="a" duration="1"><sampler id="sa"><input count="2">0 2</input>
                                       <output count="2">0 0 0 1 0 0 0 1</output></sampler>
                                       <channel target="root" property="shear" sampler="sa"/></animation></animations>)")),
                "shear is not an animatable property");
    require(rejects(make_doc("", "", R"(<animations><animation id="a" duration="1"><sampler id="sa"><input count="2">0 2</input>
                                       <output count="2">0 0 0 1 0 0 0 1</output></sampler>
                                       <channel target="root" property="rotation" sampler="sa" interpolation="cubic"/></animation></animations>)")),
                "cubic interpolation is not supported");
    require(rejects(make_doc("", "", R"(<animations><animation id="a" duration="1"><sampler id="sa"><input count="2">0 2</input>
                                       <output count="2">0 0 0 1 0 0 0 1</output></sampler>
                                       <channel target="root" property="rotation" sampler="sa"/>
                                       <channel target="root" property="rotation" sampler="sa"/></animation></animations>)")),
                "one channel per target and property");

    // ---- §15 collisions ---------------------------------------------------------------
    require(accepts(make_doc("", "", R"(<collisions><body id="c" node="root" type="dynamic"><shape type="sphere" radius="0.5"/></body></collisions>)")),
                "a sphere body on the root node is valid");
    require(rejects(make_doc("", "", R"(<collisions><body id="c" node="root" type="dynamic"><shape type="sphere"/></body></collisions>)")),
                "a sphere shape requires a radius");
    require(rejects(make_doc("", "", R"(<collisions><body id="c" node="root" type="dynamic"><shape type="capsule" radius="0.5" height="0"/></body></collisions>)")),
                "capsule height must be positive");
    require(rejects(make_doc("", "", R"(<collisions><body id="c" node="root" type="dynamic"><shape type="box" extent="1 2"/></body></collisions>)")),
                "a box extent is three numbers");
    require(rejects(make_doc("", "", R"(<collisions><body id="c" node="root" type="dynamic"><shape type="mesh" geometry="g" kind="staticTriangleMesh"/></body></collisions>)")),
                "staticTriangleMesh requires a static body");
    require(rejects(make_doc("", "", R"(<collisions><body id="c" node="ghost" type="static"><shape type="sphere" radius="1"/></body></collisions>)")),
                "a body must name a node");
    require(rejects(make_doc("", "", R"(<collisions><body id="c" node="root" type="kinematic"><shape type="sphere" radius="1" scale="2"/></body></collisions>)")),
                "shape-local scale is unsupported");
    require(rejects(make_doc("", "", R"(<collisions><body id="c" node="root" type="sleeping"><shape type="sphere" radius="1"/></body></collisions>)")),
                "body type must be static, dynamic or kinematic");

    // ---- §16 scene and §17 limits -----------------------------------------------------
    require(accepts(make_doc("", "", "", R"(<node id="root"><node id="child"><mesh ref="p"/></node></node>)")),
                "nesting is by containment");
    require(rejects(make_doc("", "",
                             R"(<cameras><camera id="ca" type="orthographic"><xmag value="1"/><ymag value="1"/></camera>
                                <camera id="cb" type="orthographic"><xmag value="1"/><ymag value="1"/></camera></cameras>)",
                             R"(<node id="root"><camera ref="ca"/><camera ref="cb"/></node>)")),
                "at most one camera per node");
    require(rejects(geometry_doc(R"(<geometry id="g2"><positions count="16777216">0 0 0</positions><indices count="3">0 1 2</indices></geometry>
                                  <primitive id="p2" geometry="g2" material="m"/>)")),
                "positions.count is capped at the 24-bit ceiling");
    require(rejects(make_doc(R"(<assets><textureSet id="s">
                                <image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="*" default="true"/>
                                <image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="*"/>
                                <image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="*"/>
                                <image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="*"/>
                                <image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="*"/>
                                <image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="*"/>
                                <image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="*"/>
                                <image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="*"/>
                                <image assetId="t" vkFormat="VK_FORMAT_R8G8B8A8_SRGB" when="*"/>
                                </textureSet><asset id="t" type="texture" src="a.ktx2"/></assets>)")),
                "a textureSet holds at most eight variants");

    // ---- writer and pool packer -------------------------------------------------------
    {
        g3d::XmlElement root("g3d");
        root.attr("version", "1.0");
        auto& metadata = root.child("metadata");
        metadata.child("license").attr("src", "a&b<c>.txt").text("x & <y>");
        const auto xml = g3d::serialize_xml(root);
        require(xml.find("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n") == 0, "writer emits the XML declaration");
        require(xml.find("src=\"a&amp;b&lt;c&gt;.txt\"") != std::string::npos, "writer escapes attribute values");
        require(xml.find(">x &amp; &lt;y&gt;</license>") != std::string::npos, "writer escapes text nodes");
        require(g3d::serialize_xml(root) == xml, "writer serialization is deterministic");
    }
    {
        std::vector<g3d::BufferSpec> specs(2);
        specs[0].id = "buf_static";
        specs[0].align = 4;
        g3d::ViewSpec positions;
        positions.id = "v_pos";
        positions.bytes.assign(36, 0x11);
        g3d::ViewSpec indices;
        indices.id = "v_idx";
        indices.target = "elementArrayBuffer";
        indices.bytes.assign(6, 0x22);
        specs[0].views = {positions, indices};
        specs[1].id = "buf_morph";
        specs[1].align = 256;
        g3d::ViewSpec morph;
        morph.id = "v_morph";
        morph.bytes.assign(12, 0x33);
        specs[1].views = {morph};

        const auto packed = g3d::pack_pool(specs);
        require(packed.valid(), "pack_pool accepts valid buffer and view specs");
        require(packed.buffers.size() == 2 && packed.views.size() == 3, "pack_pool emits every declaration");
        require(packed.bytes.size() == 268, "pack_pool aligns buffers and pads the pool");
        if (packed.valid() && packed.buffers.size() == 2 && packed.views.size() == 3 && packed.bytes.size() == 268) {
            require(packed.buffers[0].byte_offset == 0 && packed.buffers[0].byte_length == 54 &&
                    packed.buffers[0].align == 16, "packer promotes buffer align to at least 16");
            require(packed.buffers[1].byte_offset == 256 && packed.buffers[1].byte_length == 12 &&
                    packed.buffers[1].align == 256, "packer puts the next buffer on its align boundary");
            require(packed.views[0].byte_offset == 0 && packed.views[0].byte_length == 36 &&
                    packed.views[1].byte_offset == 48 && packed.views[1].byte_length == 6 &&
                    packed.views[2].byte_offset == 0 && packed.views[2].byte_length == 12,
                    "packer aligns views to 4 bytes and elementArrayBuffer views to 16");
            require(packed.bytes[0] == 0x11 && packed.bytes[35] == 0x11 && packed.bytes[48] == 0x22 &&
                    packed.bytes[53] == 0x22 && packed.bytes[256] == 0x33 && packed.bytes[267] == 0x33,
                    "packer copies view bytes to their declared offsets");
            bool zero_padding = true;
            for (std::size_t i = 36; i < 48; ++i) zero_padding = zero_padding && packed.bytes[i] == 0;
            for (std::size_t i = 54; i < 256; ++i) zero_padding = zero_padding && packed.bytes[i] == 0;
            require(zero_padding, "packer zero-fills every gap");
        }
    }
    {
        require(!g3d::pack_pool({}).valid(), "packer requires at least one buffer");
        g3d::BufferSpec bad;
        bad.id = "buf";
        bad.align = 24;
        require(!g3d::pack_pool({bad}).valid(), "packer rejects a non-power-of-two align");
        g3d::ViewSpec view;
        view.id = "view";
        bad.align = 16;
        bad.views = {view};
        require(!g3d::pack_pool({bad}).valid(), "packer rejects an empty view");
        view.bytes.assign(16, 0);
        view.byte_stride = 6;
        bad.views = {view};
        require(!g3d::pack_pool({bad}).valid(), "packer rejects a non-multiple-of-4 stride");
        view.byte_stride = 20;
        require(!g3d::pack_pool({bad}).valid(), "packer rejects a stride longer than the view");
        view.byte_stride = 0;
        view.target = "uniformBuffer";
        require(!g3d::pack_pool({bad}).valid(), "packer rejects an unsupported target");
        view.target = "arrayBuffer";
        g3d::ViewSpec duplicate = view;
        bad.views = {view, duplicate};
        require(!g3d::pack_pool({bad}).valid(), "packer rejects duplicate view ids");
    }
    {
        auto view = [](const std::string& id, std::size_t size, const std::string& target = "arrayBuffer",
                       long long stride = 0) {
            g3d::ViewSpec spec;
            spec.id = id;
            spec.target = target;
            spec.byte_stride = stride;
            spec.bytes.assign(size, 0);
            return spec;
        };
        std::vector<g3d::BufferSpec> specs(3);
        specs[0].id = "buf_static";
        specs[0].align = 256;
        specs[0].views = {
            view("v_body_verts", 9216, "arrayBuffer", 36),
            view("v_face_pos", 1536),
            view("v_face_nrm", 384),
            view("v_face_uv0", 1024),
            view("v_body_idx", 1200, "elementArrayBuffer"),
            view("v_face_idx", 1800, "elementArrayBuffer"),
        };
        specs[1].id = "buf_morph";
        specs[1].align = 16;
        specs[1].views = {view("v_morph_pos", 4608), view("v_morph_nrm", 1152)};
        specs[2].id = "buf_skin";
        specs[2].align = 16;
        specs[2].views = {view("v_ibm", 320)};
        const auto canonical = g3d::pack_pool(specs);
        require(canonical.valid() && canonical.bytes.size() == 21248,
                "packer reproduces the canonical sample's 21 248-byte pool size");
        if (canonical.valid() && canonical.buffers.size() == 3 && canonical.views.size() == 9) {
            require(canonical.buffers[0].byte_offset == 0 && canonical.buffers[0].byte_length == 15160 &&
                    canonical.buffers[1].byte_offset == 15168 && canonical.buffers[1].byte_length == 5760 &&
                    canonical.buffers[2].byte_offset == 20928 && canonical.buffers[2].byte_length == 320,
                    "packer matches the canonical sample's buffer table");
            require(canonical.views[0].byte_offset == 0 && canonical.views[1].byte_offset == 9216 &&
                    canonical.views[2].byte_offset == 10752 && canonical.views[3].byte_offset == 11136 &&
                    canonical.views[4].byte_offset == 12160 && canonical.views[5].byte_offset == 13360 &&
                    canonical.views[6].byte_offset == 0 && canonical.views[7].byte_offset == 4608 &&
                    canonical.views[8].byte_offset == 0,
                    "packer matches the canonical sample's view table");
        }
    }
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "g3d-writer-tests";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);

        g3d::BufferSpec buffer;
        buffer.id = "buf";
        g3d::ViewSpec positions;
        positions.id = "v_pos";
        positions.bytes.resize(36);
        const float coords[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
        std::memcpy(positions.bytes.data(), coords, sizeof(coords));
        g3d::ViewSpec indices;
        indices.id = "v_idx";
        indices.target = "elementArrayBuffer";
        indices.bytes = {0, 0, 1, 0, 2, 0};
        buffer.views = {positions, indices};
        const auto packed = g3d::pack_pool({buffer});
        require(packed.valid(), "writer integration fixture packs");

        g3d::XmlElement root("g3d");
        root.attr("version", "1.0");
        auto& mesh = root.child("mesh");
        require(g3d::append_pool(mesh, packed, "m.bin"), "append_pool writes a valid pool and its declarations");
        auto& geometry = mesh.child("geometry");
        geometry.attr("id", "g");
        auto& position_stream = geometry.child("positions");
        position_stream.attr("count", 3).attr("view", "v_pos").attr("componentType", "float32");
        auto& index_stream = geometry.child("indices");
        index_stream.attr("count", 3).attr("view", "v_idx").attr("componentType", "uint16").attr("topology", "triangles");
        auto& primitive = mesh.child("primitive");
        primitive.attr("id", "p").attr("geometry", "g").attr("material", "m");
        auto& materials = root.child("materials");
        materials.child("material").attr("id", "m");
        auto& scene = root.child("scene");
        auto& node = scene.child("node");
        node.attr("id", "root");
        node.child("mesh").attr("ref", "p");

        std::string error;
        require(g3d::write_document(dir / "model.g3d", root, packed, "m.bin", &error),
                "write_document writes a valid XML document and its pool");
        const auto loaded = g3d::load(dir / "model.g3d");
        require(loaded.valid(), "the written document round-trips through load()");
        if (!loaded.valid())
            for (const auto& d : loaded.diagnostics)
                std::printf("    written model: %s\n", d.message.c_str());
        require(std::filesystem::exists(dir / "m.bin") &&
                std::filesystem::file_size(dir / "m.bin", ec) == packed.bytes.size(),
                "write_document writes the pool at the declared relative path");
        require(!g3d::write_document(dir / "mismatch.g3d", root, packed, "other.bin", &error) && !error.empty(),
                "write_document rejects a pool src mismatch");
        require(!std::filesystem::exists(dir / "mismatch.g3d"), "a rejected document is not written");
        std::filesystem::remove_all(dir, ec);
    }

    // ---- repository samples -----------------------------------------------------------
#ifdef G3D_SAMPLES_DIR
    const std::filesystem::path samples = G3D_SAMPLES_DIR;
    for (const char* name : {"primitives/triangle.g3d", "primitives/square.g3d",
                             "primitives/sphere.g3d", "primitives/cylinder.g3d", "primitives/torus.g3d",
                             "primitives/flat.g3d"}) {
        const auto parsed = g3d::load(samples / name);
        require(parsed.valid(), std::string("repository sample parses: ") + name);
        if (!parsed.valid())
            for (const auto& d : parsed.diagnostics) std::printf("  %s:%zu: %s\n", name, d.line, d.message.c_str());
    }
    {
        const auto character = samples / "v1/character.g3d";
        std::ifstream file(character, std::ios::binary);
        std::ostringstream xml;
        xml << file.rdbuf();
        const auto parsed = g3d::parse(xml.str(), character);
        require(parsed.valid(), "repository sample parses structurally: v1/character.g3d");
        if (!parsed.valid())
            for (const auto& d : parsed.diagnostics) std::printf("  v1/character.g3d:%zu: %s\n", d.line, d.message.c_str());
        const auto loaded = g3d::load(character);
        bool missing_pool = false;
        for (const auto& d : loaded.diagnostics)
            if (d.message.find("cannot open pool file") != std::string::npos) missing_pool = true;
        require(!loaded.valid() && missing_pool,
                "canonical sample reports its deliberately absent pool file");
    }
#endif

    if (failures) { std::printf("%d check(s) failed\n", failures); return 1; }
    std::printf("all checks passed\n");
    return 0;
}
