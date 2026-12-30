# Importing Meshopt and Draco geometry

Use Node.js 22 or newer to convert a trusted local glTF 2.0 model into a single
GLB before packaging the game. From the repository root run

```sh
npm ci --prefix tools/gltf --ignore-scripts
mkdir -p build
node tools/gltf/import.mjs path/to/vehicle.gltf build/vehicle.glb
```

The input can also be a GLB. Keep any referenced buffers and textures beside the
source at their original relative paths. The importer reads local files and
refuses to replace an existing destination. It embeds images and geometry in the
output, which can be larger than the source. Only ship the resulting GLB. The
C build and game do not need Node.js or either decoder.

The importer handles `EXT_meshopt_compression`, `KHR_meshopt_compression` and
`KHR_draco_mesh_compression`. It expands quantized coordinates from
`KHR_mesh_quantization` without applying a second round of lossy compression.
Any loss in the source is permanent. The importer rejects other declared
extensions, including optional ones, so unsupported material effects cannot
disappear silently. The [runtime's glTF limits](../../README.md#loading-a-gltf-scene)
still apply, including a 64 MiB limit on the resulting file.

## Checking a truck and its wheel pivots

Build the native Rover replay and run the importer checks from the repository root.

```sh
cmake -S . -B build/host -DNN3D_HEADLESS=ON -DNN3D_BUILD_TESTS=ON -DNN3D_BUILD_EXAMPLES=ON
cmake --build build/host --target rover_truck_core_test
npm test --prefix tools/gltf -- "$PWD/build/host/examples/rover/rover_truck_core_test"
```

The checks compress the public truck with all three encodings in temporary
storage. Each decoded truck must preserve the source decoder's geometry and
base colours, load through the C engine, bind all four wheels and replay the
drive. A second fixture checks normalized positions, UVs and embedded image bytes.
