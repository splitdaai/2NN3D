"""Convert one OBJ or 2D texture to lossless runtime buffers using a native decoder."""
import argparse
from pathlib import Path
import struct
from subprocess import run
from tempfile import TemporaryDirectory
import zlib

HEADER = struct.Struct("<8sIIII")
COUNTS = struct.Struct("<II")


def encode(kind, raw):
    """Preserve the original upload buffers, compressing each stream independently."""
    first, second = COUNTS.unpack_from(raw)
    data = memoryview(raw)[COUNTS.size:]
    if kind == "mesh":
        magic = b"NN3DM001"
        split = first * 48
        if len(data) != split + second * 4 or second % 3:
            raise ValueError("invalid mesh layout")
        packed = zlib.compress(data[:split], 9)
        indices = zlib.compress(data[split:], 9)
    elif kind == "texture":
        magic = b"NN3DT001"
        if len(data) != first * second * 4:
            raise ValueError("invalid RGBA8 layout")
        packed = zlib.compress(data, 9)
        indices = b""
    else:
        raise ValueError("unknown asset type")
    header = HEADER.pack(magic, first, second, len(packed), len(indices))
    checksum = zlib.adler32(indices, zlib.adler32(packed, zlib.adler32(header)))
    return header + struct.pack("<I", checksum) + packed + indices


def compile_asset(reader, kind, path):
    """Run a host build of the original mesh and texture loaders before packing."""
    if kind == "copy":
        return path.read_bytes()
    with TemporaryDirectory() as folder:
        raw = Path(folder) / "raw"
        run([reader, kind, path, raw], check=True)
        return encode(kind, raw.read_bytes())


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--reader", required=True, type=Path, help="native nn3d_asset_source")
    cli.add_argument("kind", choices=("mesh", "texture"))
    cli.add_argument("source", type=Path)
    cli.add_argument("destination", type=Path, help="a new file")
    args = cli.parse_args()
    payload = compile_asset(args.reader, args.kind, args.source)
    with args.destination.open("xb") as output:
        output.write(payload)
