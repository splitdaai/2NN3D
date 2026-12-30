"""Generate BC3 and lossless textures from a red-over-blue image using Khronos KTX-Software."""

import sys
from pathlib import Path
from struct import pack
from tempfile import TemporaryDirectory
from zlib import compress

from make_memory import chunk

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from compile_ktx import compile_ktx


if __name__ == "__main__":
    header = pack(">IIBBBBB", 8, 8, 8, 6, 0, 0, 0)
    rows = b"".join((b"\0" + bytes(rgba) * 8) * 4
                    for rgba in [(255, 0, 0, 255), (0, 0, 255, 255)])
    with TemporaryDirectory() as folder:
        source = Path(folder) / "rows.png"
        source.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
                           + chunk(b"IDAT", compress(rows)) + chunk(b"IEND", b""))
        for target in ("bc3", "lossless"):
            output = Path(__file__).with_name("rows.ktx2" if target == "bc3" else "plain.ktx2")
            output.write_bytes(compile_ktx("ktx", source, target))
