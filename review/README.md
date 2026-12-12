# 2NN3D change verification

These are local experiments against [upstream 0b1805c](https://github.com/StealthDobie/2NN3D/commit/0b1805c0b9caf48fa3d15d4a9ca4f74d3a79ee68). Revisions are pinned so the measurements stay tied to the code under test. The five-draft combination used the first five rows. The seven-change combination also included the normal and shadow changes. The experimental pipeline branch and game data are absent from both.

| Change | Fork commit | Individual checks |
| --- | --- | --- |
| Easing | [8b7563d](https://github.com/splitdaai/2NN3D/commit/8b7563da68f77d0a4a87ead97748c5271c0eda65) | [Evidence](85/) |
| Terrain and camera | [c941413](https://github.com/splitdaai/2NN3D/commit/c9414134fe531bfd9f1c64981029768cda496807) | [Evidence](86/) |
| Interpolation | [1ee9310](https://github.com/splitdaai/2NN3D/commit/1ee9310740d76e614b835c6a6d47ca7dad17a771) | [Evidence](88/) |
| OBJ | [14f93c9](https://github.com/splitdaai/2NN3D/commit/14f93c9d1cdc2a222bf503f77859e526e37fcd1e) | [Evidence](90/) |
| Frustum | [46ec18c](https://github.com/splitdaai/2NN3D/commit/46ec18c928881d89f80deea223d91cd635f74640) | [Evidence](92/) |
| Normal matrix | [c2d48d1](https://github.com/splitdaai/2NN3D/commit/c2d48d1286d457561d4dae5c0e589a8af0dafa39) | [Evidence](normal/) |
| Directional shadow filtering | [da575a2](https://github.com/splitdaai/2NN3D/commit/da575a2ada1f83dec7a84b6539b8df2374a4484c) | [Evidence](shadow/) |

## Results

- [Five revisions](five/) passed all eight Emscripten Release CTest tests and nine MSVC x64 invocations. The replay matched all 300 steps and five stored checkpoints. Chrome 158 on Windows passed the renderer in strict mode, Rover's self-test and its grayscale variant.
- [Seven revisions](seven/) passed all eight tests in both Emscripten headless Debug and full Release. The official WebGL 2 harness passed strict comparison on an RTX 5080, with a maximum channel difference of one and zero pixels above one. Both Rover checks passed. [Source overlap](changes.json) is limited to different functions in mat.c. A three-way merge kept both sets of edits.
- [Shadow captures](https://github.com/splitdaai/2NN3D/tree/6a008e3dac1163cc2794370c696be852ff1a546b/review/shadows) used the same 1024 × 1024 shadow map on both backends. Native measurements used the project's GPU fixture in a hidden GLFW context on the same GPU. WebGL used the Emscripten build with SDL3.
- [Normal matrix captures](https://github.com/splitdaai/2NN3D/tree/1e7fb909927d5b3de1741b813bec228ebbf4bfec/review/normal) used an additional rotated mesh in the stock render path. The stock golden did not require replacement.

Local results do not indicate GitHub CI approval. Linux Xvfb, llvmpipe, live sockets, native fuzzing and other GPU vendors were outside these runs.

## Reproduction

Use the engine checkout at the relevant revision. For the exact integration test in a disposable clone, start with the pinned upstream revision and merge the indicated fork commits in table order, with a clean working directory. All seven share the same base.

```sh
emcmake cmake -S . -B web -G Ninja -DCMAKE_BUILD_TYPE=Release -DNN3D_WERROR=ON
cmake --build web
ctest --test-dir web --output-on-failure
```

For the headless variant add `-DNN3D_HEADLESS=ON`, set Debug and use a fresh output directory. For browser verification run `node run-web.cjs /path/to/web` from this evidence directory with Playwright and Chrome installed. The script serves only the local build on a loopback port, requests strict comparison and injects the Rover self-test argument into the served HTML in memory.

The [OBJ](90/) and [visibility](92/) directories include CSV data and Windows comparison programs. For each measurement, place a clean copy of 0b1805c at review/original and the corresponding PR source at review/90/engine or review/92/engine. Run compare.cmd or visibility.cmd from the corresponding directory with Python 3 and MSVC 2022 Build Tools. Use a fresh copy because the scripts regenerate the CSV. These are isolated CPU measurements. They do not measure whole-game FPS.

