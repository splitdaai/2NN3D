"""Regenerate the two 8-by-8 linear RGB reflection probe faces."""

from pathlib import Path

HERE = Path(__file__).resolve().parent
SIZE = 8

if __name__ == "__main__":
    header = f"P6\n{SIZE} {SIZE}\n255\n".encode("ascii")
    black = bytes((0, 0, 0))
    red = bytes((255, 0, 0))
    half_red = bytes((128, 0, 0))
    split_row = black * (SIZE // 2) + red * (SIZE // 2)
    (HERE / "probe-split.ppm").write_bytes(header + split_row * SIZE)
    (HERE / "probe-half-red.ppm").write_bytes(header + half_red * (SIZE * SIZE))
