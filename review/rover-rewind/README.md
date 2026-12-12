# Rover prediction and correction

These lossless images show [the reviewed build](https://github.com/splitdaai/2NN3D/commit/2ecc88c249c6bc229bea87d196205b241be0e556) running `rover --rewind`. The game replays a saved player against stationary peers. A separate spring smooths only the displayed correction.

| Frame | What to look for |
| --- | --- |
| [39](039.png) | The drive is in progress. The next tick saves the player. |
| [52](052.png) | Rover has replayed 12 steps. The probe hits at tick 40 and misses at 52. The spring starts with a 7.8 cm offset. After one display step, 7.7 cm remains. |
| [180](180.png) | The remaining offset rounds to 0.0 cm. The two query results stay visible. |

The images were read from the real renderer on a GeForce RTX 5080 with desktop GL 3.3, Release, 1280 × 720 and a display scale of 1. An offscreen test adapter supplied a clock at 60 Hz and simulated the platform boundaries. No physical input or browser was involved. To reproduce the sequence, build the engine and run `./build/examples/rover/rover --rewind` from the repository root. The time between displayed frames will depend on your computer.

The spring starts from the most recent presented player pose. The one-frame command `rover --rewind --self-test correction.ppm` has no preceding frame. It samples the uncorrected display first, so it shows 23.2 / 23.3 cm on this course. The saved file includes the HUD. Both runs show the same historical hit and live miss.

These are review images on the fork. They leave the engine PR and its reference assets unchanged.
