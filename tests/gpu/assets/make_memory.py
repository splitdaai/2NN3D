"""Generate the in-memory texture fixture using only the Python standard library."""

from pathlib import Path
from struct import pack
from zlib import compress, crc32


def chunk(tag, data):
    return pack(">I", len(data)) + tag + data + pack(">I", crc32(tag + data))


if __name__ == "__main__":
    # Filter byte zero, then two RGB pixels per row, top to bottom.
    rows = bytes((0, 230, 80, 30, 220, 140, 10,
                  0, 15, 110, 220, 50, 90, 230))
    header = pack(">IIBBBBB", 2, 2, 8, 2, 0, 0, 0)
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
           + chunk(b"IDAT", compress(rows)) + chunk(b"IEND", b""))
    Path(__file__).with_name("memory.png").write_bytes(png)
