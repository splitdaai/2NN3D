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

The 512 × 512 linear RGB faces `probe-stripes.png` and `probe-stripes-green.png`
were created for nn3d under the same license. Their red columns repeat 0, 255,
255, 0. A 128 × 128 reflection should average all four columns. Only the +Z
face has green light, so cosine weighting gives it more than a third of the
diffuse response along +Z.

Regenerate all four files from the repository root with
`python3 -B tests/gpu/assets/make_probes.py`.

## KTX2 rows

`rows.ktx2` and `plain.ktx2` are generated red-over-blue 8 × 8 images created for these
tests under the repository licence. Regenerate them with Khronos KTX-Software 4.4.2
on PATH using `python3 -B tests/gpu/assets/make_ktx.py`. The first file takes the
UASTC to BC3 route. The second takes the lossless zlib RGBA8 route. Both share
the same source pixels and bottom-left orientation.
