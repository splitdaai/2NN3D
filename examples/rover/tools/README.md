## Asset generation

`gen_assets.py` puts the terrain colour into `textures/terrain.pack` using the
[shared pack writer](../../../tools/asset_pack.py). Pack generation is reproducible
with the same Python and zlib versions.

`gen_assets.py` writes the crate, the rover, the heightfield, the terrain colour, and the sky faces into `../assets`. Output is deterministic. The height image is 65 pixels square with byte 255 meaning 6 metres, matching `DEMO_TERRAIN_CELL_M` and `DEMO_HEIGHT_SCALE_M` in `demo.c`.
