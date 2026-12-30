# Compiling game assets and browser releases

## Individual meshes and images

Use a native C11 compiler, Python 3.9 or newer with zlib and a dedicated build
directory. The headless source reader uses the same OBJ parser and image
decoder as the game. The command writes a new file and refuses to overwrite it.

```sh
cmake -S . -B build/host -DNN3D_HEADLESS=ON -DNN3D_BUILD_TESTS=OFF -DNN3D_BUILD_EXAMPLES=OFF
cmake --build build/host --target nn3d_asset_source
python3 -B tools/compile_asset.py --reader build/host/nn3d_asset_source mesh examples/spaceship/assets/meshes/hull.obj build/hull.n3m
python3 -B tools/compile_asset.py --reader build/host/nn3d_asset_source texture tests/gpu/assets/white.ppm build/white.n3t
```

Load files with [compiled.h](../include/nn3d/compiled.h) on little-endian
targets with IEEE binary32 floats, including WebAssembly.

| Input | Loader | Upload | Release CPU storage |
| --- | --- | --- | --- |
| Triangle or quad OBJ | `compiled_mesh_load` | `mesh_upload` | `mesh_cpu_deinit` |
| 2D image | `compiled_image_load` | `texture_upload_rgba` | `compiled_image_deinit` |

Start with zeroed storage. Check each status, free decoded data even when an
upload fails, and retain the original colour space for textures. Image rows are
bottom-first to match `texture_load_2d`. Meshes retain positions, normals, UVs,
tangents, triangle order and 32-bit indices. The two arrays inflate separately.
The loader accepts up to 8,192 vertices, 32,768 indices or a 4,096 × 4,096 RGBA8
image. Each file carries a version, dimensions, byte counts and an Adler-32
checksum for accidental damage. Only ship assets produced by a trusted build.

The lossless compression applies to stored buffers. GPU storage uses the same
formats as the original loaders. Tiny OBJ files and already compressed textures
can be smaller in their source formats. Compare complete package sizes.

## Per-game release profiles

The [Spaceship example](../examples/spaceship/README.md#compact-web-release)
builds a native reader and then runs Emscripten with size optimization and link-time
optimization. Pass `--reader build/host/nn3d_asset_source` to reuse a native reader.
Keep the game source and its dedicated output directory separate.

Pass a relative or absolute path to compile a game in another repository.
A bare example name such as `spaceship` selects the bundled example. Use
`./spaceship` to select a local directory of the same name.

```sh
python3 -B tools/compile_game.py "../External Game" --build build/compact
```

The tool sets `NN3D_WEB_TARGET` to the game directory. CMake adds the
directory after defining `nn3d_main`. If the game's `CMakeLists.txt` normally
fetches the engine, guard that step with `if(NOT TARGET nn3d_main)`.
External packages go in `build/compact/web/game`. The executable name
defaults to the directory name. Set `target` in the game's `release.json`
when they differ or the directory name contains spaces.

```json
{"target": "pilot", "modules": [], "assets": {"level.txt": "copy"}}
```

Register web inputs in CMake with paths relative to the game's `assets`
directory and declare the same paths in `release.json`.

```cmake
add_executable(pilot game.c)
target_link_libraries(pilot PRIVATE nn3d_main)
if(EMSCRIPTEN)
    nn3d_web_assets(pilot level.txt)
endif()
```

Each `assets` value is `mesh`, `texture` or `copy`. Source builds preload the
original files. In a release profile, `NN3D_COMPILED_ASSETS` tells the game to
use compiled loaders for the converted paths. Unlisted stage files are excluded
from the preload list. Missing required inputs fail the build.

The `modules` list explicitly retains optional modules. The build tools leave
feature selection to the game author so data-driven features remain predictable.

| Name | CMake option | When disabled |
| --- | --- | --- |
| `gltf` | `NN3D_WITH_GLTF` | Omits cgltf, glTF import and GPU upload, and the world loader. |
| `instances` | `NN3D_WITH_INSTANCES` | Omits grass, instance draws and their shader sources. A nonempty instance pass returns `RENDER_ERR_ARG`. |

Both CMake options default to on. To disable either when embedding the engine,
turn off `NN3D_BUILD_TESTS` and `NN3D_BUILD_EXAMPLES` for the library build.
The full tests and examples require both modules.
