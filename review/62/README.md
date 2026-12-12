# Instanced grass in Rover

[Source tested at `c6f8e75`](https://github.com/splitdaai/2NN3D/tree/c6f8e755759ebd2b47a468bd89575c33567ca53a)

The GPU test submitted **20,736 tufts in one instanced draw** on macOS and in Chrome.
The scene took three draws and 124,556 triangles including the ground and block.

## Measured render time

Each number is the median of three run means in milliseconds. Each run warmed up the
320 × 180 scene, rendered 32 frames and read the framebuffer once at the end. The same
ground and block remained visible in both cases. The measurements exclude swap and
display scheduling.

| Renderer | Grass off (ms) | Grass on (ms) |
| --- | ---: | ---: |
| Native OpenGL | 0.015638 | 0.833995 |
| Chrome WebGL 2 | 0.031250 | 0.468750 |

Chrome measured whole milliseconds across 32 frames. One grass-off run was below
that resolution. These numbers describe this test scene and include readback cost.

Apple M4 Pro, Release builds, Emscripten 7.0.5 and headless Chrome 158.0.8127.108
using ANGLE Metal. Run `ctest --test-dir build -V -R nn3d_gpu_test` on desktop.
Serve the web build and open `tests/gpu/nn3d_gpu_test.html` for WebGL 2.

## Verification

- All 34 native and 20 WebAssembly CTests passed. Both builds produced the same
  99-sample scatter hash `5b7af053` across 11 cells on the constrained terrain.
- Both renderers submitted 36 visible cells. Changing wind time changed 16,491
  pixels. Returning to the initial time reproduced the exact image.
- The block darkened 401 grass pixels in the shadow check. The grass itself made
  no shadow-map draw. A fully culled field left the image and bind counts unchanged.
- A separate browser run requested a multisampled canvas and observed four samples.
  Alpha-to-coverage was enabled for the grass draw and disabled again afterward.
- A local CPU check of 1,048,576 cell tests per run recorded median times of 47.07
  and 15.19 ns per cell before and after the visibility optimization. All five
  pairs counted 478,720 visible cells. This measures culling in isolation.

See the [run log](results.txt) and [performance overlay](overlay.png).

## Rover controls

Press **G** to scatter grass. The HUD reports the instances submitted and cells visible.
Use **Y** for the queue preview. With both enabled, the HUD shows the queue counts.
The original 1280 × 720 canvas matched byte for byte after both options were switched off.

| Initial scene | Grass enabled |
| --- | --- |
| ![Original Rover scene](rover-off.png) | ![Rover grass and cell counters](rover-on.png) |

![Grass and queue previews enabled together](rover-both.png)
