# G3D — Geometry Three-Dimensional

G3D is a 3D model format based on readable XML and auxiliary files for geometry, materials, textures, animations, and collision data. This repository provides an early C++20 library and command-line validator.

> **Development status:** early implementation. The parser, byte-free validator, pool reader and pool writer/packer target the draft v1.0 root `<g3d version="1.0">`. `parse()` checks every rule visible in the document alone; `load()` additionally checks a declared `.bin` pool against its metadata and decoded stream semantics (BINARY.md §2–§7, FORMAT.md §9–§11). The writer API emits XML and packs deterministic zero-padded pools, and [docs/GLTF_TO_G3D.md](docs/GLTF_TO_G3D.md) fixes the glTF 2.0 conversion decisions. `.ktx2` payloads and G3D Archives (`.g3da`) are not read, so a clean `g3d-tool validate` is not full conformance — [docs/FORMAT.md](docs/FORMAT.md) §19 states the boundary.

## Build

Requirements: CMake 3.20+, a C++20 compiler, and CTest.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

## CLI

```sh
g3d-tool validate path/to/model.g3d
g3d-tool inspect path/to/model.g3d
g3d-tool --help
```

`g3d-tool validate` runs the parser, the validator and then the pool reader: root and version, top-level section names and order, unknown nested elements and attributes against the per-element grammar, extension prefixes and `extensionsUsed`/`extensionsRequired` rules, §5 path policy on `src` strings, id shape and per-category uniqueness, reference resolution for every category of the §2 table, the value domains of §8–§15, the geometry, skeleton, material, camera, light, animation and collision arithmetic, the pool rules of BINARY.md §3–§7, every §17 ceiling, and — when the document declares a pool — the pool file's existence and exact size, zero-filled padding, address containment, triangle indices, unit normals, tangent `w`, skin weights/joint ranges, quantized positions and finite floats. XML handling is a deliberate subset — no DTD, external entities, CDATA or processing instructions — and `>` inside a quoted attribute value is handled, because the §8.4 `when` grammar writes `apiLevel >= 26`. Section `@src` paths are recorded, not loaded, and no `.ktx2` file is opened; `relativePath="false"` assets are exempt from the §5 archive path policy. The canonical `samples/v1/character.g3d` deliberately lacks `character.bin`, so loading it currently reports that missing pool file; `tests/fixtures/valid_pool.g3d` is the compact positive byte fixture.

## Repository layout

- `include/g3d/model.hpp` — public parser/validator model API
- `include/g3d/writer.hpp` — public XML writer and pool packer API
- `src/model.cpp` — tokenizer, collection, structure, ids and references
- `src/validate.cpp` — the semantic rules that need no bytes: domains, §17 limits, cross-element arithmetic
- `src/pool.cpp` — the byte-level pool reader and semantic checks used by `load()`
- `src/writer.cpp` — XML serialization, deterministic pool packing and validated file output
- `src/internal.hpp` — shared declarations between the implementation files; not a public header
- `tools/g3d_tool.cpp` — CLI
- `tests/` — 233 checks over §1–§17, pool bytes, the channel-selection grammar, writer/packer round-trips and the canonical pool layout, plus the six ASCII primitive samples, the structural character sample, and positive/negative binary pool fixtures
- `docs/FORMAT.md` — draft specification
- `docs/BINARY.md` — binary pool (`.bin`) and G3D Archive (`.g3da`) layout
- `docs/GLTF_TO_G3D.md` — glTF 2.0 → G3D v1.0 conversion decisions
- `docs/CONFORMANCE.md` — rule-by-rule implementation and test matrix
- `docs/REVIEW_CORRECTIONS.md` — review findings and execution order
- `samples/v1/` — canonical v1.0 sample exercising every core section
- `samples/primitives/` — Triangle, Square, Sphere, Cylinder, Torus, and Flat Plane

See [docs/FORMAT.md](docs/FORMAT.md) for coordinates, geometry streams, materials, animation, collision, references, and auxiliary-file rules, and [docs/BINARY.md](docs/BINARY.md) for the byte-level pool and archive layouts.

## Versioning

The main document declares its version with `<g3d version="1.0">`. The old `<?g3d ... ?>` processing-instruction draft is superseded.

## License

See existing repository/sample license files. A project-wide license has not yet been selected.
