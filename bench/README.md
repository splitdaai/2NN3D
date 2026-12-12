# 2NN3D engine preview

This branch combines [motion helpers](https://github.com/StealthDobie/2NN3D/pull/85),
[terrain and camera contacts](https://github.com/StealthDobie/2NN3D/pull/86) and
[scene transforms](https://github.com/StealthDobie/2NN3D/pull/88). It also adds a headless
Windows build, a repeatable CPU benchmark and an experimental spatial filter for physics.

## Run a comparison

Use a Visual Studio 2022 x64 Developer PowerShell with CMake, Ninja and C11 atomics support.
Run these commands from the project root. Both builds use the same capacities and Release
flags. The larger stack gives headroom to tests that hold several large scenes.

```powershell
$common = @("-G","Ninja","-DCMAKE_BUILD_TYPE=Release","-DNN3D_HEADLESS=ON",
    "-DNN3D_BUILD_LAB=ON","-DNN3D_SCENE_MAX_NODES=1024","-DNN3D_PHYSICS_MAX_BODIES=1024",
    "-DCMAKE_EXE_LINKER_FLAGS=/STACK:16777216")
cmake -S . -B build/ref @common -DNN3D_BLOCK_BROADPHASE=OFF
cmake -S . -B build/fast @common -DNN3D_BLOCK_BROADPHASE=ON
foreach ($dir in "build/ref","build/fast") {
    cmake --build $dir --parallel
    if ($LASTEXITCODE) { throw "Build failed" }
    ctest --test-dir $dir --output-on-failure
    if ($LASTEXITCODE) { throw "Tests failed" }
}
cmake "-DREF=build/ref/nn3d_physics_trace.exe" "-DFAST=build/fast/nn3d_physics_trace.exe" -P bench/compare.cmake
if ($LASTEXITCODE) { throw "Different traces" }
& ./build/ref/nn3d_cost.exe | Set-Content -Encoding ascii ref.csv
& ./build/fast/nn3d_cost.exe | Set-Content -Encoding ascii fast.csv
```

For a native Unix build, use the same CMake options without the MSVC linker flag,
omit the executable suffix and make sure the test stack accommodates large scenes.
Only Windows x64 was run locally for this preview. Windows builds cover core, the
Rover course reader, loopback networking and WebSocket codecs. The POSIX transport,
SDL game window, renderer and live socket tests are outside that Windows configuration.

Omit both capacity overrides to exercise the original 64 nodes and 32 bodies.
The trace client needs at least 32 of each. The timing program skips unsupported sizes.
Keep capacity macros identical in all client code and libraries. Linking the CMake target
`nn3d_core` propagates them.

## What changes

- The default solver still enumerates pairs. Set `NN3D_BLOCK_BROADPHASE=ON` to project
  each occupied shape onto the two axes with the largest spread of centres. For fewer
  than 16 slots the original pair walk remains in use.
- Each group of 32 slots has two arrays of 33 bit masks. Two-metre bins wrap every
  64 metres. Very wide intervals use a catch-all mask. Wrapping and old bins may cause
  extra checks. The same geometric contact functions still decide which pairs interact.
- Candidates are processed in ascending slot order. Contact corrections update both
  participants before the next query. A pass with zero contacts ends the solve early.
  Lots of overlaps, very large shapes or repeated bin aliases can still lead to
  quadratic work. This is a discrete solver and fast objects can still tunnel.
- Mask storage adds 264 bytes of stack per 32 configured slots, rounded up. At 1,024
  bodies this is 8,448 bytes beyond the existing positions buffer. No extra per-world
  fields or heap allocations are needed. Both measurement clients default to off.
- Scene interpolation skips spare capacity, composes live nodes in parent order and
  computes local TRS matrices directly. Only occupied nodes below count have live poses.
  The trace comparison below isolates solver variants. The scene tests cover presentation.

## How to read the output

The trace compares 5,762 state hashes per capacity. Four seeds, ten layouts, three
ground conditions and 48 ticks each give 5,760 hashes. Two ticks at full capacity
exercise the final slot. The layouts include holes, moving contacts, tangent and scaled
shapes, vertical walls and static shelves. The client rejects nonfinite positions and
velocities. The hash covers the simulation fields in `src/core/replay_hash.c`. Equal
hashes on these inputs are evidence for repeatability within this build, without
establishing bit identity across all inputs, compilers or architectures.

The cost client records nine batches after four warm-up calls and batch calibration.
Each CSV row reports median, minimum and maximum **batch average** milliseconds per call.
Run builds sequentially on a quiet machine. The range is useful for spotting interference.

| Row | Work timed |
| --- | --- |
| grid | One physics tick on a 32-column grid with 2 m spacing |
| shuffled | Same grid with a repeatable permutation of body slots |
| pairs | Overlapping pairs, including position resets |
| crowded | Boxes spaced 0.87 m apart, including position resets |
| vertical | One vertical column with 2 m spacing |
| interpolate | Presentation at alpha 0.5 with unchanged root poses |
| animated | Presentation at alpha 0.5 between different root positions, scales and rotations |

The physics tests use 1 m dynamic boxes, zero gravity, a 1/60 s step and no terrain.
The last two rows measure transform interpolation alone. There is no character skinning,
rendering, game logic, network traffic or input processing in these timings.

To compare a different revision, compile this branch's `bench/cost.c` against that
revision's headers and core sources. Match capacities, floating-point options, compiler,
optimization and hardware. Switching the filter off here still includes all three PRs.
