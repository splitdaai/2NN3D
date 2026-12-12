# Two-driver Rover seat and reset check

This small headless client runs twice against the same 2NN3D checkout. It uses
the game's own course, terrain, demo callbacks, handshake, prediction, delayed
replicas and camera. The display and sound devices are stubbed. There are no
network sockets, graphics requirements or extra libraries.

## Run

Use CMake, Ninja and a C11 compiler. With this folder next to a checkout named
`2NN3D`, run these commands in this folder on Linux or macOS.

```sh
cmake -S . -B out -G Ninja -DENGINE=../2NN3D -DCMAKE_BUILD_TYPE=Release
cmake --build out
ctest --test-dir out -V
```

On Windows use a Visual Studio x64 developer shell with LLVM Clang and CMake 3.29+
on PATH. Use the following first command, then the same build and CTest commands.

```bat
cmake -S . -B out -G Ninja -DENGINE=../2NN3D -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_LINKER_TYPE=SYSTEM
```

To run under Node, activate Emscripten, prefix the first Unix command with
`emcmake` and use a fresh output directory throughout. The Node executable reads
course assets from the checkout. To compare checkouts, give each its own out
directory and pass the path to the engine root in ENGINE.

## Reading the result

The test exits zero for matching positions and unit forward vectors within 0.0001.
It intentionally fails on the unmodified 30560dc checkout.

1. Try Tab before joining and verify that it has no effect.
2. Drive far enough to distinguish both cars. Verify the ordinary midpoint.
3. Change seats on a frame with no simulation step. Compare both car positions,
   both headings and the chase camera with the new driver's predicted state and
   the exact remote pose sampled from that driver's delayed track.
4. Hold R on seat two. Verify its spawn before and after the next fixed step,
   and require exactly one local reset command.
5. Drive and swap back. Detach the camera, swap again and verify the eye stays
   in place. Release the room and check that the borrowed spawn was restored.
6. Repeat with a fresh room and scene.

On a Windows x64 run of the original code, Tab left the selected car up to
4.675 m from its expected position. Seat two's reset was off by 3 m before
the first step and 1.5 m at its midpoint. With the fix both errors were zero.
CTest reports all failures separately.

The test includes convoy.c directly to inspect the two pose samples without
adding an API for this check. It does not exercise a physical GPU, live input
device or in-place reconnection. It checks presentation after the normal game
callbacks and does not change any engine sources.
