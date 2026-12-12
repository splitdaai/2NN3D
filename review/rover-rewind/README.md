# Rover prediction and correction

These lossless images show [the reviewed build](https://github.com/splitdaai/2NN3D/commit/5daa6ed1b5ee47e1a07da7ff30f440c7e1c4e613) running `rover --rewind`. The game replays a saved player against stationary peers. A separate spring smooths only the displayed correction.

| Frame | What to look for |
| --- | --- |
| [39](039.png) | The drive is in progress. The next tick saves the player. |
| [52](052.png) | Rover has replayed 12 steps. The probe hits at tick 40 and misses at 52. The spring has 38.3 cm left to settle. |
| [180](180.png) | The remaining offset rounds to 0.0 cm. The two query results stay visible. |

The images were read from the real renderer on a GeForce RTX 5080 with desktop GL 3.3, Release, 1280 × 720 and a display scale of 1. An offscreen test adapter supplied a clock at 60 Hz and simulated the platform boundaries. No physical input or browser was involved. To reproduce the sequence, build the engine and run `./build/examples/rover/rover --rewind` from the repository root. The time between displayed frames will depend on your computer.

These are review images on the fork. They leave the engine PR and its reference assets unchanged.
