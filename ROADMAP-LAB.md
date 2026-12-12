# 2NN3D field tests

Experimental branch off [0b1805c](https://github.com/StealthDobie/2NN3D/commit/0b1805c0b9caf48fa3d15d4a9ca4f74d3a79ee68). This is a discussion build for [roadmap #64](https://github.com/StealthDobie/2NN3D/issues/64). The [seven upstream PRs](https://github.com/splitdaai/2NN3D/tree/798d4202de8935fc4ea58aa43953009727b177ce/review) are tested separately. The lab includes its own prototype renderer. Leave NN3D_PIPELINE off to use the stock renderer. When enabled, a pass opts in through a borrowed pipeline pointer. Recompile the caller and engine with the same option.

![WebGL 2 materials scene](tests/road/results/materials.png)

## Local measurements

Windows x64, RTX 5080, desktop OpenGL core context and Chrome 158 WebGL 2 via ANGLE, 800 × 450, fixed sample time 0.9 seconds. Each backend draws the material scene once before capture. All 29 pairs had equal draw, triangle, instance, cell, texture-bind and floating-point-target counters. The largest mean absolute RGB difference was 0.01352 on a 0–255 scale. At most 79 pixels per pair differed by more than four levels in any channel. The harness fails above 0.1 mean error or 360 pixels over four. Matching two drivers on the same computer cannot establish appearance on other devices or production performance.

| Issue | What ran | Evidence |
|---|---|---|
| [68](https://github.com/StealthDobie/2NN3D/issues/68) | Visibility, opaque batching, sorted premultiplied blending, LOD | Reversed insertion changed zero pixels. A hidden translucent plate matched a frame with the plate removed. LOD reduced 49,155 triangles to 29,395 including shadows. |
| [62](https://github.com/StealthDobie/2NN3D/issues/62) | Seeded placement, exclusions, wind, instanced cell draws | 20,736 generated blades. The near camera submitted 16,128 in 28 cells. The full view submitted all 20,736 in 42 total draws. Wind varied with time and repeated exactly at the same time. |
| [42](https://github.com/StealthDobie/2NN3D/issues/42) | Hard and four-tap filtering with receiver slope correction | 1,486 pixels changed. Sloped receiver alone matched bypass exactly. |
| [56](https://github.com/StealthDobie/2NN3D/issues/56) | RGBA16F, forced RGBA8, tone curves, exposure, dithering | Both backends read back 128 for mid-grey, 175 at double exposure, 0 at zero exposure and 252 for ACES white under 4× light. Forcing fallback changed 244,936 pixels in WebGL. |
| [59](https://github.com/StealthDobie/2NN3D/issues/59) | GGX grid of 21 spheres with tangent-space normal option | Flat normal map and geometric normals matched byte for byte on both backends. |
| [65](https://github.com/StealthDobie/2NN3D/issues/65) | Import, hierarchy, embedded image, relative buffers, capacity and invalid fixtures | Blender tile with 1,176 vertices and embedded 128 × 128 image. Both real GLBs had zero validator errors. RiggedSimple has one non-root skinned-node warning. |
| [66](https://github.com/StealthDobie/2NN3D/issues/66) | STEP and LINEAR sampling, rotation blending, 2-joint palette, vertex and shadow deformation | Identity fixture passed. The sample has a 90-degree mesh-space basis. Tests cover shortest-arc spherical interpolation and forward, reverse and multiple loop root displacement. Rest and animated frames differed by 23,348 pixels. |

[Pixel differences and counters](tests/road/results/comparison.json) · [Native counters](tests/road/results/desktop.json) · [Validator](tests/road/results/validation.json) · [Model credits](tests/assets/road/README.md)

## Reproduction

With Emscripten, CMake, Ninja and Node available, run from the repository root. Repeat with Debug and a fresh build directory. Both configurations passed all nine CTest cases under Emscripten with warnings as errors. The headless pipeline test also passed under Emscripten with AddressSanitizer and UndefinedBehaviorSanitizer.

```sh
emcmake cmake -S . -B build-road -G Ninja -DNN3D_PIPELINE=ON -DNN3D_HEADLESS=ON -DNN3D_WERROR=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-road
ctest --test-dir build-road --output-on-failure
node tests/road/run/setup.cjs
cd road-run
node compile.cjs
node serve.cjs
```

Visit http://127.0.0.1:4720. The server only serves the four lab files. Run the following in a separate terminal in road-run for validation. The browser test requires Google Chrome.

```sh
npm install --no-save playwright gltf-validator
node validate.cjs
node test.cjs
```

For the full comparison, first run desktop.cmd in road-run with MSVC 2022 x64 Build Tools, Python with glfw, and GL_HEADERS set to a directory with GL/glcorearb.h and KHR/khrplatform.h. Then rerun node test.cjs. The desktop harness creates a hidden context. Results and captures go to evidence. The browser can run on its own but skips cross-backend checks if the native files are absent.

## Before upstream review

The public API, material defaults and asset limits need maintainer input. The opt-in path currently rejects sky and collider overlays. Object-level alpha sorting cannot resolve intersecting geometry. Grass receives shadows but does not cast them. Static batches use a caller-supplied revision, with one cached batch. The AgX curve is an approximation. The sample tangent generator is not MikkTSpace. The lab uses a separate shader, so opaque parity with every stock scene is unproven.

Use trusted local assets only. The loader limits the hierarchy and palette to 128 entries, loads the selected scene and joint dependencies, rejects unsupported required extensions and sparse data, and uses spherical linear rotation interpolation. Scene attachment is conservative for sparse slots. Rigid descendants attach in the rest pose. Animated attachment updates and independent per-instance palettes are still needed. Animated meshes without supplied bounds skip culling. The harness samples absolute clip time. It does not integrate an animation controller into the game loop. Production work still includes import fuzzing and sanitizers, wider asset and GPU coverage, per-instance playback and interrupted transition tests, platform builds, stock visual baselines and matching the repository C style. These results do not establish an FPS gain or complete the seven upstream issues.

