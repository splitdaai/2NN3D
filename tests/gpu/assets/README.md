# GPU fixtures

## Reload fixtures

`red.material` and `green.material` tint the ridge and the replacement block.
`copy.frag` preserves the image, `swap.frag`
exchanges red and blue, and `wrong.frag` deliberately uses the wrong type for the
post effect's time uniform. All five were made for nn3d under the repository licence.

## In-memory texture

Regenerate `memory.png` with `python3 tests/gpu/assets/make_memory.py`. The 2 × 2 RGB
image uses four distinct colours to check decoding and row order. It was created
for nn3d under the repository licence.

## Reflection probe fixtures

`probe-split.ppm` and `probe-half-red.ppm` were created for nn3d's GPU tests and
are available under the repository's license. Each is a raw 8 × 8 RGB PPM.
The split face has four black columns and four red columns, with black on
the left. The other face is filled with RGB (128, 0, 0), approximating the
split face's final mip. The GPU test loads the split image as +Z and uses
the half-red image for the other five faces.

Regenerate both files from the repository root with
`python3 tests/gpu/assets/make_probes.py`.
