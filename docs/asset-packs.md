# Loading an asset pack

[asset_pack.h](../include/nn3d/asset_pack.h) reads a bounded pack from a native or virtual
filesystem path. `asset_pack_create` validates the index and keeps the file open.
Use `asset_pack_size` to size a buffer, then `asset_pack_read` to read just the named
entry. Call `asset_pack_destroy` to close the file. Keep the file unchanged while it
is open and serialize reads through the same handle.

For loader diagnostics, pass `&pack`, `&error` and the path to
`asset_pack_create_detailed`. On failure, `asset_pack_error_t` identifies the field
and the one-based record number. For example, a duplicate second key reports record
2 and field `key`. Record zero means a file-level problem such as an invalid count.
Success clears both fields.

With a graphics context current, pass an encoded image to
[`texture_load_2d_memory`](../include/nn3d/texture.h). After the upload returns, the game
can release its encoded bytes. Release the GPU texture with `texture_deinit`.

`NN3DPK01` starts with that eight-byte magic, followed by a little-endian 32-bit entry
count from 1 to 256. Each 72-byte index record contains a 64-byte key field, a
little-endian 32-bit absolute file offset and a little-endian 32-bit payload length.
Keys contain 1 to 63 ASCII bytes in the range `!` through `~`, followed by a zero
terminator and zero padding. Keys are case-sensitive lookup names sorted in strictly
increasing byte order. Payloads immediately follow the index in record order, with
no gaps or trailing bytes. Payloads must be 1 byte to 16 MiB and the entire file is
limited to 64 MiB. The pack preserves payload bytes, so games can store compressed images
such as PNGs.

Import `write_pack` from [`tools/asset_pack.py`](../tools/asset_pack.py) in a Python build
script. Pass a `pathlib.Path` and a mapping from keys to encoded bytes. Add nn3d's
`tools/` directory to the script's Python module search path. See
[Rover's generator](../examples/rover/tools/gen_assets.py) for a caller and the
[platform guide](../src/platform/README.md#shipped-asset-packs) for packaging.
