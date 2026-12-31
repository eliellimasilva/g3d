# G3D v1.0 conformance matrix

**Status:** initial matrix for the draft v1.0 specification.
**Scope:** every normative rule in `FORMAT.md` and `BINARY.md`, mapped to the component
that owns it, its current implementation state, and its test coverage.

This matrix is descriptive, not normative. A rule is only *implemented* when the named
component enforces it; a rule marked *partial* has the byte-free part enforced and the
byte-level part still missing. `g3d-tool validate` therefore remains a structural check,
not a conformance verdict (`FORMAT.md` §19).

## Status legend

| status | meaning |
|---|---|
| implemented | enforced by the named component and covered by `tests/test_model.cpp` |
| partial | enforced where the rule needs no external bytes; payload part pending |
| pending | specified but not enforced by any component yet |
| n/a | runtime/applicability note; not verifiable offline |

Components: **parser** (`src/model.cpp`), **validator** (`src/validate.cpp`),
**pool reader** (`src/pool.cpp`, called by `load()` and `load_archive()`), **pool
writer/packer** (`src/writer.cpp`), **KTX2 reader/encoder** (not implemented),
**archive** (`src/archive.cpp` and `include/g3d/archive.hpp`, `.g3da` reader/packer and
embedded-document loader), **converter** (not implemented; decisions in
`docs/GLTF_TO_G3D.md`), **runtime** (not implemented).

## FORMAT.md rules

| rule | requirement | component | status | tests / notes |
|---|---|---|---|---|
| §2 | exactly one root `<g3d version="1.0">`; root id/version errors | parser | implemented | minimal document, unsupported version, missing version, multiple roots |
| §2 | top-level sections at most once and in dependency order; `scene` required | parser | implemented | duplicate/out-of-order/unknown section, missing scene, scene with no node |
| §2 | XML declaration optional; other processing instructions rejected | parser | implemented | parser rejects any PI other than `<?xml ...?>` |
| §2 | DOCTYPE, external DTDs and entities prohibited | parser | implemented | `<!...` rejected before any resolution |
| §2 | CDATA has no valid v1.0 use | parser | implemented | `<!` and `]]>` rejected |
| §2 | comments/whitespace do not affect semantics | parser | implemented | comment tokenizer |
| §3 | unknown non-namespaced element/attribute is an error at any nesting level | parser | implemented | per-context element/attribute allowlist; unknown nested element, attribute and misspelled `componenttype` tests |
| §3 | extension prefixes must be declared via `xmlns:` and listed in `extensionsUsed` | parser | implemented | optional extension subtree/attribute accepted; undeclared/unlisted prefix and default `xmlns` rejected |
| §3 | `extensionsRequired` must be implemented or fail; every required entry also used | parser | implemented | required entries rejected (reader implements none) and subset check test |
| §3 | unknown extension content preserved on re-emit | parser | pending | optional content is ignored; no re-emit path |
| §4 | id syntax `[A-Za-z_][A-Za-z0-9_.-]*` | validator | implemented | `validate_ids` |
| §4 | per-category id uniqueness, including global joint uniqueness and morph targets | parser/validator | implemented | duplicate asset/geometry/joint tests; `skeleton/@nodes` uses joint ids |
| §4 | every reference resolves per §2 table | parser/validator | implemented | unresolved primitive/node/camera/light/skeleton/skin/buffer/view/sampler/target and others |
| §4 | same id may be reused across categories | parser | implemented | `body` geometry/primitive/material/node |
| §4 | `skeleton/@nodes` names joints, each joint matches a scene node | parser/validator | implemented | joint→node and node-only `@nodes` tests |
| §5 | section is inline or `src`, never both; external section has no recursion | parser + loader | implemented | path policy, empty-section enforcement, recursion check and inlining in `load()`/`load_archive()` |
| §5 | relative path policy: no absolute, URL, drive, backslash, `..` or escape | parser | implemented | applied to asset/pool/license/section `src`; `relativePath=false` exempt; files not opened |
| §5 | `asset/@relativePath=false` not allowed in `.g3da` | archive | implemented | `load_archive()` rejects it; unit fixture with application-private asset |
| §6 | numeric spelling (dot decimal, no `+`/NaN/Inf), finite values | parser/validator | implemented | `number_text`, `+3`, comma, text arrays |
| §6 | transforms: translation/rotation/scale arity, normalized quaternion, non-zero scale | validator | implemented | node transform tests |
| §6 | image origin top-left +V down; exporter/runtime conversion, no double flip | runtime | pending | fixture pending (missing asymmetric-UV sample) |
| §7 | metadata fields and ISO-8601 `createdAt` | parser | pending | `<metadata>` content is not validated yet |
| §7 | `license/@src` vs inline text mutually exclusive, §5 path policy | parser | pending | — |
| §8.1 | `<asset>` requires id and non-empty src; `type` only `texture` | parser | implemented | `<asset>` collection |
| §8.1 | published asset `src` ends in `.ktx2` | validator | implemented | warning for non-KTX2 |
| §8.2 | XML must not duplicate KTX2 header dimensions/format/srgb | parser | implemented | `<asset>` forbidden attributes test |
| §8.2 | `kind` ∈ {2d, cube, 2dArray} | validator | implemented | kind domain test |
| §8.3 | KTX2 identifier, header, no supercompression, native `vkFormat`, DFD/levels | KTX2 reader | pending | requires real KTX2 fixtures |
| §8.3 | `kind`, `layer` and `textureSet` rule-6 agreement against headers | KTX2 reader | pending | `layer` vs `kind` statically checked; header `layerCount` pending |
| §8.4 | closed `when` grammar and one `default="true"` per set | validator | implemented | valid forms, unclosed call, bad identifier, default-count tests |
| §8.4 | `prefer` integer; satisfied-variant selection at runtime | validator/runtime | partial | syntax checked; runtime selection pending |
| §9 | joint graph single-root, acyclic, `parent` same skeleton | validator | implemented | cycle/single-root/parent tests |
| §9 | `inverseBindMatrices` count = joints, float32 | validator | implemented | matrix count/type tests |
| §9 | `skin` ⇔ `joints0`/`weights0`; `maxInfluences` ∈ {1,2,4}; bind mode `linear` | validator | implemented | skin-stream/bind tests |
| §9 | weight sums, normalized values, joint index ranges, zero-weight tail rule | pool reader | implemented | valid/malformed weights and joint fixtures in `test_model.cpp`; `valid_pool.g3d` |
| §10 | stream table: allowed `componentType`, normalisation, count arithmetic, topology | validator | implemented | stream/domain/count/morph tests |
| §10 | indices in `[0, positions.count)`, unit normals, `tangent.w` ±1, weights, quantized values | pool reader | implemented | binary fixtures for out-of-range indices, non-unit normals, bad tangent `w`, non-finite floats and quantized range |
| §10 | pool addressing and containment arithmetic (§BINARY 3–7) | validator/pool reader | implemented | static arithmetic plus exact pool size, buffer containment and byte addressing fixtures |
| §10 | inline base64 prohibited | parser | pending | no base64 detection; streams are text/view only by structure |
| §10 | pixel colours 0..1 / byte-decoded `colors0` range | pool reader | pending | component count (3 or 4) stays XML-only; see FORMAT.md §19 |
| §11 | morph count ≤ 8, `<target>` count, dense `targetPositions`/`targetNormals` size | validator | implemented | morph tests |
| §11 | primitive `morphWeights` count = morph count; weights in [0, 1] | validator | partial | count checked; values not range-checked |
| §12 | material scalar domains, alphaMode/alphaCutoff, workflow `metallicRoughness` | validator | implemented | material tests |
| §12 | texture slot `texCoord`, `layer` vs `kind`, `colorspace` vs `vkFormat`, ORM channels | validator | implemented | channel grammar enforced: `channel` letters on occlusion, `channelG/B/A` roughness/metallic roles on metallicRoughness, default/duplicate/occupied-channel rules; node tested for `texCoord`/`colorspace`/`layer` |
| §12 | slot UV transform attribute domains | validator | pending | not validated |
| §13 | camera/light type domains, required/exclusive fields, cone and range rules | validator | implemented | camera/light tests |
| §14 | animation duration, sampler input/output counts, property/interpolation domains, unique (target, property) | validator | implemented | animation tests |
| §14 | input strictly increasing/non-negative/≤ duration; output components per property | pool reader | partial | input monotonicity and finiteness checked for pool-backed streams; output component count derived from channels |
| §14 | `channel/@target` resolves node or primitive; morphWeights requires morph geometry | parser/validator | implemented | target reference + morph channel tests |
| §15 | body/shape domains, positive shape parameters, compound shapes, `staticTriangleMesh` static-only, no local scale | validator | implemented | collision tests |
| §16 | exactly one scene root, containment nesting, ≤1 camera per node, node transform rules | validator | implemented | scene tests |
| §17 | document 8 MiB and depth 64 ceilings | parser | implemented | `load()` checks size before reading; depth aborts before allocating deeper frames |
| §17 | count ceilings: positions/indices, geometries, primitives, nodes, joints, textures, set members, morph targets, maxInfluences | validator | implemented | limit tests |
| §17 | archive ceiling constants | archive | implemented | packer enforces 65 536 entries, 1024-byte names, ≤ 4 GiB − 1 entries and 8 MiB header+table; reader enforces the same limits before allocating entry state |
| §18 | no network fetch, no script/library execution, no unchecked allocation | parser/archive | partial | DOCTYPE/DTD blocked, unknown entities unresolved, size/depth checked; archive checks header/table bounds and limits before allocating; pool reads exact declared size; KTX2 reader pending |
| §19 | reference implementation coverage boundary kept explicit | docs | implemented | this matrix plus §19 |
| — | converter mapping contract (outside FORMAT/BINARY rules) | docs | pending | `docs/GLTF_TO_G3D.md` decisions recorded; converter implementation absent |

## BINARY.md rules

| rule | requirement | component | status | notes |
|---|---|---|---|---|
| §2 | little-endian; no pool header/magic/index; pool opened only via `pool/@src` | pool reader | implemented | exact-size, missing, truncated and oversized pool fixtures; path resolved from document directory |
| §3 | absolute offset formula and overflow-checked 64-bit sums | validator/pool reader | implemented | static span/overflow arithmetic plus pool containment and overflow fixtures |
| §4 | alignment: component boundary, view 4/16, buffer align power-of-two, stride multiple of 4 | validator/pool reader/writer | implemented | static rules implemented; packer promotes buffer align to >=16, aligns views 4/16, zero-fills gaps and reproduces the canonical layout; archive uses its own §9.4 alignments |
| §4 | non-zero padding is an error; misaligned component inside stride is a warning | validator/pool reader | implemented | warning plus zero-padding scan for views, interleaved strides and gaps between views |
| §5 | `componentType` domain per stream | validator | implemented | type-table tests |
| §6 | normalized mapping, affine quantization, unsigned-only, `min`/`max` tolerance | validator/pool reader | implemented | box/type checks plus decoded quantized-range, unit-normal and tangent-`w` fixtures |
| §7 | stream is ASCII xor view, never both/neither; containment formula | validator | implemented | mode and containment tests |
| §7 | published archive uses pool; ASCII arrays stay authoring-only | archive | implemented | `load_archive()` rejects ASCII streams in geometry, morphs, inverse bind matrices and animation samplers; pool bytes validated via §3–§7 |
| §8 | canonical file naming (`pool.bin` inside `.g3da`) | archive | implemented | `pack_archive()` stores `pool.bin`; `load_archive()` requires `<pool src="pool.bin">` and kind `bin`; CLI `pack` canonicalizes the embedded `<pool/@src>` |
| §9 | `.g3da` header (64 B), CRC32, entry records, sorting, alignment, zero padding, determinism | archive | implemented | round-trip, deterministic order, header/record fields, alignment checks, tamper cases and CLI pack/validate/inspect fixture |
| §9.6 | safe read order, path-traversal gate, non-overlap, per-entry CRC, content digest | archive | implemented | tamper fixtures for short file, magic, version, flags, header CRC, entry CRC, alignment, traversal name, unsorted names, overlap, padding and SHA-256 |
| §9.7 | archive limits: 65536 entries, 1024-byte names, <4 GiB entries, 8 MiB header+table | archive | implemented | packer rejects over-limit entry count, name length and header+table; reader checks count/name/entry-size/header+table limits before continuing |
| §10 | pool length/padding and archive integrity mechanisms | pool reader/archive | implemented | pool reader enforces exact length and zero padding; writer/packer emits deterministic zero-padded pools; `.g3da` header CRC32, entry CRC32 and optional SHA-256 validated |

## Verification commands

| check | command |
|---|---|
| library and semantic tests | `ctest --test-dir build --output-on-failure` |
| CLI accepts positive pool fixture | `./build/g3d-tool validate tests/fixtures/valid_pool.g3d` |
| canonical sample reports its absent pool | `./build/g3d-tool validate samples/v1/character.g3d` (expects exit 1 until `character.bin` exists) |
| CLI rejects negative fixture | `./build/g3d-tool validate tests/fixtures/invalid_missing_scene.g3d` (expects exit 1) |
| archive pack/validate/inspect | `ctest --test-dir build --output-on-failure` (fixture `g3d-cli-pack`, `g3d-cli-archive-validate`, `g3d-cli-archive-inspect`) |
| both build types | CI workflow runs Debug and Release |

When a rule changes status, update this matrix in the same change as the implementation
and its test. The matrix is part of the review checklist in `REVIEW_CORRECTIONS.md` §6.4
and §8.
