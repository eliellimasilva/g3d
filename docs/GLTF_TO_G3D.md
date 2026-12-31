# glTF 2.0 → G3D v1.0 conversion decisions

**Status:** mapping decisions for the upcoming converter. The converter itself is not
implemented yet; this document fixes the choices the writer/packer and validator must
be able to rely on. A change here is a converter contract change, not an excuse for a
lossy silent import.

The target is a pool-backed G3D v1.0 document for a glTF 2.0 core asset. The G3D
Archive (`.g3da`) and a complete KTX2 encode path remain separate deliverables.

## 1. Supported input and failure policy

- Input is glTF 2.0 JSON (`.gltf` with external or data-URI buffers) or binary `.glb`.
  Accessors, sparse accessors, interleaved bufferViews and byteStride are decoded before
  mapping; G3D output never copies glTF's buffer layout blindly.
- Core geometry, materials, skins, cameras, animations and morph targets are in scope.
  `KHR_lights_punctual` and `KHR_materials_emissive_strength` are mapped as described
  below. Any other extension that changes geometry, materials, animation or camera/light
  meaning is a hard error unless it is explicitly listed in §8.
- The converter must fail loudly rather than approximate: unsupported topology, shear or
  non-TRS matrices, more than four skin influences, more than eight morph targets, more
  than two UV sets, `CUBICSPLINE` animation, and unsupported material extensions are all
  errors. Warnings are reserved for non-visual metadata such as custom `_` attributes.
- Output is deterministic: glTF array order is preserved unless a rule below explicitly
  remaps by index; IDs are derived as in §2; no timestamp or filesystem order is emitted.

## 2. Units, axes and numeric conventions

- Distance is metres, angles are radians, time is seconds, matching both formats.
- glTF is treated as already matching G3D's right-handed, `+Y` up, `+Z` forward frame:
  no axis swap, reflection, winding flip, quaternion reorder or matrix transpose.
- Quaternions are glTF `XYZW` and remain `XYZW`; matrices are column-major and
  column-vector (`M = T * R * S`, `M_global = M_parent * M_local`), identical to G3D §6.
- UVs keep the glTF top-left origin with `+V` down. There is no UV flip. Normal maps keep
  the OpenGL-style `+green = +tangent Y` convention.
- Numeric output is finite and uses the G3D number grammar; NaN and infinity are errors.

## 3. IDs, names and ordering

- A G3D id must match `[A-Za-z_][A-Za-z0-9_.-]*`. For each glTF category, use the glTF
  `name` when it already matches that grammar and is unique in its category; otherwise
  use a deterministic fallback: `node_<i>`, `mesh_<i>`, `primitive_<m>_<p>`,
  `geometry_<m>_<p>`, `material_<i>`, `skin_<i>`, `skeleton_<i>`, `animation_<i>`,
  `camera_<i>`, `light_<i>`, `asset_<i>`. On collision append `_2`, `_3`, …
- References are resolved by glTF index first and written as the generated ids, so names
  never affect which object a reference points to.
- Material names stay descriptive (`<material name="…">`) and are not references.
- Morph target ids use `mesh.extras.targetNames[i]` when valid and unique inside the
  geometry; otherwise `target_<i>`.
- Buffers, views and streams are emitted in deterministic geometry order as described in
  §5: geometry order, then the fixed G3D stream order.

## 4. Scene and nodes

- Select glTF's default scene, or scene 0 when `scene` is omitted. No scenes is an error.
- Every node reachable from the selected scene becomes a G3D `<node>` in the same
  hierarchy. Nodes outside the selected scene are not converted; a skin joint or
  animation target outside the selected scene is an error because G3D joints and
  animation targets must exist in the document.
- If the selected scene has one root, that node is the root. If it has several roots,
  wrap them in a synthetic `<node id="root">` and make that the single scene root. The
  synthetic id uses the §3 collision rule if needed.
- `translation`, `rotation` and `scale` map directly. A glTF `matrix` is decomposed into
  `T * R * S`; matrices with shear are rejected. Negative determinant is represented by
  one negative scale component (X by default) and a proper rotation. Zero scale
  components are rejected.
- Node attachments map to G3D children: a camera becomes `<camera ref>`, a light becomes
  `<light ref>`, and a primitive instance becomes `<mesh ref>` as many times as the glTF
  mesh has primitives. A node can carry multiple `<mesh ref>` children (§16).
- `KHR_lights_punctual` on a node maps its light index to `<light ref>`.

## 5. Meshes, primitives and geometry streams

- Only triangle primitives are supported: glTF `mode` omitted or `4` (`TRIANGLES`). Other
  modes are errors. An indexless triangle primitive is converted by synthesizing
  sequential indices `0, 1, 2, …`; index count must be divisible by three.
- One G3D `<geometry>` is emitted per glTF mesh primitive (id `geometry_<m>_<p>`). One
  G3D `<primitive>` binds it to a material; a missing glTF material uses one synthesized
  `default` material matching the glTF metallic-roughness defaults.
- A node references the generated primitive(s). If the same glTF mesh is instanced with
  different skins, morph weights, or per-node morph animation, the converter emits
  separate primitive instances (and a separate skinned geometry when the vertex skin
  streams differ) so G3D's primitive-level `skin` and `morphWeights` remain exact.
- Every primitive is emitted with explicit pool declarations: one buffer per geometry
  (`buf_<geometry>`, `align="16"`), one tight `bufferView` per stream
  (`view_<geometry>_<stream>`, `byteStride="0"`, `byteOffset="0"`), and the pool file
  named `<document-stem>.bin`. Stream views are ordered `arrayBuffer` except
  `indices`, which uses `target="elementArrayBuffer"`. The writer/packer in
  `include/g3d/writer.hpp` produces this layout with zero padding.
- The glTF attribute mapping is:

| glTF attribute | G3D stream | Output representation |
|---|---|---|
| `POSITION` | `positions` | `float32`, 3 components; only `FLOAT` accessors are accepted (no `KHR_mesh_quantization`) |
| `NORMAL` | `normals` | `float32`, 3 components, unit length within `1e-4`; zero/non-finite vectors are errors |
| `TANGENT` | `tangents` | `float32`, 4 components; xyz normalized, `w` emitted as exact `+1` or `-1` after validating the input sign |
| `TEXCOORD_0`, `TEXCOORD_1` | `uv0`, `uv1` | decoded to `float32`; normalized integer inputs are decoded to `[0,1]`; `TEXCOORD_2+` is an error |
| `COLOR_0` | `colors0` | decoded to `float32` RGBA; a `VEC3` source gets `alpha = 1` |
| `JOINTS_0` | `joints0` | `uint8` when the skin has at most 256 joints, otherwise `uint16` |
| `WEIGHTS_0` | `weights0` | normalized `uint16`, four components, decoded weights renormalized so the quantized values sum to 65535 |

- `JOINTS_1`/`WEIGHTS_1` and any other skin stream are errors: G3D v1.0 supports at most
  four influences. A primitive referenced by a skinned node must carry both `JOINTS_0`
  and `WEIGHTS_0`; skin streams without a skin are errors. Trailing unused influences
  get weight zero and repeat the last active joint, satisfying G3D's zero-tail rule.
- `indices` are emitted as `uint16` when the geometry has at most 65 536 positions and
  `uint32` otherwise; glTF `UNSIGNED_BYTE` indices widen to `uint16`. Values must be in
  `[0, positions.count)`. Output `topology` is always `triangles`; winding is unchanged.
- Unknown attribute semantics other than glTF custom `_` attributes are errors. Custom
  `_` attributes are not representable in G3D v1.0 and are dropped with a warning.
- Sparse accessors are densified before packing. No automatic quantization is performed:
  output positions, normals, tangents, UVs and colors stay `float32`.

### Morph targets

- A glTF primitive's `targets` array maps to one G3D `<morph count="N">`; more than eight
  targets is an error. Every target must contain `POSITION`; `NORMAL` is optional;
  `TANGENT` morph targets and sparse storage are handled by densifying deltas first, and
  unsupported target semantics are errors.
- `targetPositions` is `float32`, count `N × positions.count`, stored target-major: all
  vertex deltas of target 0, then target 1, and so on. If any target has `NORMAL`, emit
  `targetNormals` in the same target-major layout and fill missing target normals with
  zero deltas; if none has `NORMAL`, omit the stream.
- `mesh.weights` maps to `primitive/@morphWeights` when present; values must be in
  `[0, 1]`. When absent, omit the attribute (G3D defaults to zero weights). The count
  must equal the morph target count. Target ids are assigned by §3.

## 6. Materials and textures

The only v1.0 workflow is metallic-roughness; `KHR_materials_pbrSpecularGlossiness` and
all other material models are errors. glTF defaults are resolved explicitly so the
output does not depend on omitted fields:

| glTF source | G3D output |
|---|---|
| `pbrMetallicRoughness.baseColorFactor` | `<baseColor r g b a>`; numeric values copied unchanged |
| `baseColorTexture` | `<baseColor colorspace="srgb"><texture assetId texCoord colorspace="srgb"/></baseColor>` |
| `metallicFactor`, `roughnessFactor` | `<metallic value>`, `<roughness value>` |
| `metallicRoughnessTexture` | `<metallicRoughness><texture assetId texCoord channelG="roughness" channelB="metallic"/></metallicRoughness>` |
| `occlusionTexture` | `<occlusion strength="…"><texture assetId texCoord channel="r"/></occlusion>` |
| `normalTexture` | `<normal scale="…"><texture assetId texCoord colorspace="linear"/></normal>` |
| `emissiveFactor` | `<emissive r g b>` |
| `emissiveTexture` | `<emissive><texture assetId texCoord colorspace="srgb"/></emissive>` |
| `KHR_materials_emissive_strength` | `<emissive strength="…">`; default 1 when omitted |
| `alphaMode` | `opaque`, `mask` or `blend` |
| `alphaCutoff` | emitted for `mask`; glTF's default `0.5` is made explicit when omitted |
| `doubleSided` | emitted as `true`/`false`; `premultiplied="false"` |

- `texCoord` values other than 0 or 1 are errors because G3D defines only `uv0`/`uv1`.
- Texture sources map as follows once the KTX2 pipeline exists: each glTF image becomes a
  G3D `<asset type="texture">` with `src="textures/<id>.ktx2"` and `kind="2d"`; base
  color and emissive are encoded as sRGB formats, normal/occlusion/metallic-roughness as
  linear formats, with no supercompression and with a complete mip chain. A material
  `texture` references the generated assetId. `KHR_texture_basisu` KTX2 payloads may be
  passed through only when they satisfy the same G3D §8.3 rules.
- glTF sampler state (filters and wrap modes) has no G3D v1.0 material slot field. A
  non-default glTF sampler is therefore an error rather than a silent change of
  appearance.
- `KHR_texture_transform` is not mapped until G3D defines the composition order and
  meaning of `<transform scale offset rotation>`; assets using it are errors.
- Palette/`KHR_materials_variants`, unlit, clearcoat, sheen, specular, transmission,
  volume, IOR, anisotropy and similar appearance extensions are errors.

## 7. Skeletons, skins and inverse bind matrices

- Each glTF skin becomes one G3D `<skeleton>` and one `<skin>`; `skin.joints` order is
  preserved because it defines vertex joint indices and inverse bind matrix order.
- Each joint id is the id of the corresponding scene node (§3). A joint's G3D `parent`
  is its glTF parent node when that parent is also in `joints`; otherwise `parent=""`.
  The resulting joint graph must have exactly one root and no cycles. Multiple roots or
  cycles are errors.
- `inverseBindMatrices` is copied as `float32` column-major 4×4 in joint order. When
  glTF omits it, the converter emits identity matrices, matching glTF's default skin
  behaviour. `<bind node="<joint-root>" mode="linear"/>` is emitted for the single root.
- `maxInfluences` is `4` for glTF skins (the only count representable by glTF's
  `JOINTS_0`/`WEIGHTS_0` streams in this mapping).

## 8. Animations

- Each glTF animation becomes one G3D `<animation>` with `duration` equal to the largest
  input key time. A duration of zero or non-finite is an error. Channel input times must
  be strictly increasing, non-negative and at most the duration.
- glTF target paths map directly: `translation` → `translation`, `rotation` →
  `rotation`, `scale` → `scale`. glTF `weights` targets become G3D
  `morphWeights` channels on the affected primitive(s).
- Because a G3D `morphWeights` channel targets a primitive, not a node, a weights channel
  for a node-targeted glTF mesh uses the node's primitive instance(s) from §5; if a
  shared primitive cannot isolate that node's animation, a distinct primitive instance
  is emitted. A weights channel requires the primitive's geometry to have morph data.
- glTF output accessors are reshaped to G3D's entry count: scalar weights output of
  `key_count × target_count` values becomes `key_count` entries of `target_count`
  floats each; translation/scale have 3 components and rotation has 4. A sampler shared
  by channels is reused only when the reshaped representation is identical.
- `STEP` and `LINEAR` map to `step` and `linear`; `CUBICSPLINE` is an error. A channel
  targets only an existing node or primitive, and a duplicate `(target, property)` pair
  within one animation is an error.
- Animations are sampled as authored; no time rescaling or extrapolation is added. G3D's
  implicit clamp outside `[0, duration]` applies.

## 9. Cameras and lights

- Perspective cameras map `yfov`, optional `aspectRatio`, `znear` and finite `zfar`
  directly. glTF's default of an infinite `zfar` (field omitted) is an error because
  G3D v1.0 requires a finite `zfar > znear`.
- Orthographic cameras map `xmag`, `ymag`, `znear` and `zfar` when present; their
  magnification must be positive. A camera node becomes `<camera ref>`.
- `KHR_lights_punctual` maps directional, point and spot lights to G3D `<light>` with
  type, colour, intensity, range and cone angles copied. Missing glTF defaults are
  resolved explicitly (spot inner cone `0`, outer cone `π/4`, colour white, intensity 1).
  G3D spot lights require both cone angles; directional lights never carry `range`. The
  node extension becomes `<light ref>`.

## 10. Extensions policy

| extension | decision |
|---|---|
| `KHR_lights_punctual` | supported, maps to `<lights>` and node `<light ref>` |
| `KHR_materials_emissive_strength` | supported, maps to `emissive/@strength` |
| `KHR_texture_basisu` | texture source only, accepted when the KTX2 payload satisfies G3D §8.3; the encoder/validator path is still pending in this repository |
| `KHR_mesh_quantization` | error: output streams follow the fixed representation in §5 |
| `KHR_draco_mesh_compression`, `EXT_meshopt_compression` | error until a decoder is wired in |
| `KHR_texture_transform` | error until G3D fixes UV transform composition |
| `KHR_animation_pointer`, `KHR_materials_variants`, `KHR_materials_unlit`, `KHR_materials_specular`, `KHR_materials_clearcoat`, `KHR_materials_sheen`, `KHR_materials_transmission`, `KHR_materials_volume`, `KHR_materials_ior`, `KHR_materials_anisotropy`, `KHR_materials_dispersion`, `KHR_materials_iridescence` | error: no lossless G3D v1.0 representation |
| `KHR_xmp_json_ld`, unknown non-visual metadata | ignored with a warning; never used as a reference |

`extensionsRequired` entries outside the supported list are always errors. The mapping
deliberately does not emit G3D XML from glTF extensions directly: G3D's extension
round-trip path is not implemented yet, and its reserved extension namespaces must not
be invented by the converter.

## 11. Output checks

Before returning success the converter must:

1. serialize the XML and accept it with `g3d::parse()`;
2. pack the pool with `g3d::pack_pool()` and check `PackedPool::valid()`;
3. write the document and pool with `g3d::write_document()`;
4. reload the written document with `g3d::load()` and accept it with no diagnostics
   other than documented warnings.

The writer/packer and reference validator are the acceptance check; a converter that
would need a validator exception to accept its output is not conforming to these
decisions.
