# 2NN3D predicted player check

Use the #74 checkout with `nn3d/control_replay.h` and `physics_step_single`.
The kit builds just that checkout's headless core and two small clients.
It needs no assets, SDL, socket service or package installation in the checkout.

Use a C11 compiler, CMake, Ninja, Node.js 18+ and an activated Emscripten SDK.
From this directory, with the engine in a sibling directory called `2NN3D`, run
the following on Linux or macOS. Replace `../2NN3D` in both commands as needed.

```sh
cmake -S . -B native -G Ninja -DENGINE=../2NN3D -DCMAKE_BUILD_TYPE=Release
cmake --build native
emcmake cmake -S . -B wasm -G Ninja -DENGINE=../2NN3D -DCMAKE_BUILD_TYPE=Release
cmake --build wasm
node pair.cjs native/authority wasm/client.cjs
```

On Windows, use the x64 Visual Studio developer prompt with LLVM Clang
(`clang.exe`), CMake 3.29+, Ninja and Emscripten on PATH. The system linker is
explicit so this also works without lld-link. The engine's existing ease.c uses
a file-scope expression rejected by MSVC's C compiler.

```bat
cmake -S . -B native -G Ninja -DENGINE=../2NN3D -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_LINKER_TYPE=SYSTEM
cmake --build native
emcmake cmake -S . -B wasm -G Ninja -DENGINE=../2NN3D -DCMAKE_BUILD_TYPE=Release
cmake --build wasm
node pair.cjs native/authority.exe wasm/client.cjs
```

For Debug change both build types and use fresh build directories. Leave the
engine capacities at their defaults. Builds enable strict warnings, disable
floating-point contraction and check the 64 KiB WebAssembly stack.

## Reading the result

A successful run prints six JSON records and exits zero. The native process writes
its command counts and final replay hashes to stderr. Each profile runs 600 commands
at 60 Hz, including jumps, changes of direction, contact with a static wall, and
wrap of both command and snapshot sequence numbers.

| Profile | Link in each direction | Seed | Accepted replies | Replayed commands after one impulse |
| --- | --- | --- | --- | --- |
| 0 | No delay or drops | 321 | 600 | No impulse run |
| 1 | 200 ms, 5% loss | 321 | 580 | 29 |
| 2 | Same with 12 ms jitter, 25% duplicates, 30% reordered by 35 ms | 739 | 463 | 33 |

All three ordinary runs require zero divergent rows and zero corrections at
threshold zero. An authority-only velocity change at tick 149 must produce one
different row and one correction. Profile 1 corrects at frame 178 and profile 2 at
182. The last run repeats profile 2 with threshold 0.001. Each frame must move the
displayed body less than 0.15 m and the final visual offset must be below 0.0001 m.

The WebAssembly client uses isolated physics, restores controller state and replays
input. The native authority uses full-world steps and checks each applied command,
replay hash and canonical player row against a second undelayed native world.
The native process hosts both seeded loopback endpoints. Pipes carry exact command
and snapshot bytes as hex, so JavaScript never rounds player fields. A snapshot
contains a 14-byte header and 59 explicit bytes of player state. Handles, pointers
and local struct padding stay local. Up to six inputs travel in each command packet.

This tests a deterministic flat-ground movement script against one static obstacle.
It does not measure real network latency, dynamic-player prediction, retained-world
queries or production server throughput. Exact row equality on these traces does
not imply identical floating-point results for all host math libraries or inputs.

## Negative control

Append `--negative-control` to the same Node command. Only the authority adds
an unannounced velocity change on tick 149 of the clean profile. Expect the first
record to show `first: 149`, one mismatch, one correction and no replayed steps.
The checker must then fail with `unexpected number of corrections` and exit 1.
Omit the flag to run the normal suite, which also checks that a declared velocity
change is handled once despite loss, reordered replies and duplicate delivery.
