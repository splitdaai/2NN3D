"""Regenerate the linear RGB reflection probe faces."""

from pathlib import Path
from struct import pack
from zlib import compress

from make_memory import chunk

HERE = Path(__file__).resolve().parent
SIZE = 8
LARGE = 512


def write_stripes(name, green):
    # Each 4x4 footprint has half red, but the central two columns are both bright.
    stripe = bytes((0, green, 0, 255, green, 0, 255, green, 0, 0, green, 0))
    rows = (b"\0" + stripe * (LARGE // 4)) * LARGE
    header = pack(">IIBBBBB", LARGE, LARGE, 8, 2, 0, 0, 0)
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
           + chunk(b"IDAT", compress(rows)) + chunk(b"IEND", b""))
    (HERE / name).write_bytes(png)


if __name__ == "__main__":
    header = f"P6\n{SIZE} {SIZE}\n255\n".encode("ascii")
    black = bytes((0, 0, 0))
    red = bytes((255, 0, 0))
    half_red = bytes((128, 0, 0))
    split_row = black * (SIZE // 2) + red * (SIZE // 2)
    (HERE / "probe-split.ppm").write_bytes(header + split_row * SIZE)
    (HERE / "probe-half-red.ppm").write_bytes(header + half_red * (SIZE * SIZE))
    write_stripes("probe-stripes.png", 0)
    write_stripes("probe-stripes-green.png", 255)
