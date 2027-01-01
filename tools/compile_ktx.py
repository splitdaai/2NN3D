"""Compile trusted PNG or Basis Universal KTX2 input into a 2D texture for nn3d."""

import argparse
import json
from pathlib import Path
from subprocess import check_output, run
from tempfile import TemporaryDirectory


def check_image(ktx, path, target):
    if path.stat().st_size > 24 * 1024 * 1024:
        raise ValueError("image exceeds the 24 MiB file limit")
    info = json.loads(check_output([ktx, "info", "--format", "json", path]))
    header = info["header"]
    sizes = header["pixelWidth"], header["pixelHeight"]
    if not info["valid"] or header["pixelDepth"] or header["layerCount"] or header["faceCount"] != 1:
        raise ValueError("expected a single 2D image")
    if not all(0 < side <= 4096 for side in sizes):
        raise ValueError("dimensions must be in [1, 4096]")
    if target == "bc3" and min(sizes) < 4:
        raise ValueError("WebGL needs at least four pixels on each side of a BC3 base level")
    lossless = header["supercompressionScheme"] == "KTX_SS_ZLIB"
    if not lossless and not all(not side & (side - 1) for side in sizes):
        raise ValueError("each dimension must be a power of two up to 4096")
    if header["levelCount"] != (0 if lossless else max(sizes).bit_length()):
        raise ValueError("supply a complete mip chain")
    descriptor = info["dataFormatDescriptor"]["blocks"][0]
    if (descriptor["flags"] != ["KHR_DF_FLAG_ALPHA_STRAIGHT"]
            or descriptor["colorPrimaries"] != "KHR_DF_PRIMARIES_BT709"
            or descriptor["transferFunction"] not in ("KHR_DF_TRANSFER_LINEAR", "KHR_DF_TRANSFER_SRGB")):
        raise ValueError("supply straight alpha with BT.709 primaries and linear or sRGB data")
    keys = info.get("keyValueData", {})
    known = {"KTXorientation", "KTXwriter", "KTXwriterScParams"}
    if keys.get("KTXorientation") != "ru" or keys.keys() - known:
        raise ValueError("supply a bottom-left texture with no custom metadata")


def compile_ktx(ktx, source, target, *, space="srgb", encode="uastc"):
    """Use hardware blocks or lossless zlib. Never re-encode existing Basis images."""
    with TemporaryDirectory() as folder:
        basis = Path(folder) / "basis.ktx2"
        if source.suffix.lower() == ".png":
            with source.open("rb") as stream:
                header = stream.read(25)
            if not header.startswith(b"\x89PNG\r\n\x1a\n") or header[24:] != b"\x08":
                raise ValueError("supply an 8-bit PNG to avoid unintended quantization")
            fmt = "R8G8B8A8_SRGB" if space == "srgb" else "R8G8B8A8_UNORM"
            options = ["--generate-mipmap", "--encode", encode]
            if target == "lossless":
                options = ["--runtime-mipmap", "--zlib", "9"]
            run([ktx, "create", "--testrun", "--format", fmt, "--assign-tf", space,
                 "--convert-texcoord-origin", "bottom-left", *options, source, basis], check=True)
        elif target == "lossless":
            raise ValueError("lossless conversion requires an original PNG")
        else:
            basis = source
        check_image(ktx, basis, target)
        if target == "lossless":
            return basis.read_bytes()
        result = Path(folder) / "blocks.ktx2"
        run([ktx, "transcode", "--testrun", "--target", target, basis, result], check=True)
        check_image(ktx, result, target)
        return result.read_bytes()


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--ktx", default="ktx", help="Khronos ktx executable")
    cli.add_argument("--target", choices=("bc3", "etc-rgba", "astc", "lossless"), required=True)
    cli.add_argument("--space", choices=("linear", "srgb"), default="srgb", help="PNG input only")
    cli.add_argument("--encode", choices=("basis-lz", "uastc"), default="uastc", help="PNG only")
    cli.add_argument("source", type=Path)
    cli.add_argument("destination", type=Path, help="a new .ktx2 file")
    args = cli.parse_args()
    output = compile_ktx(args.ktx, args.source, args.target, space=args.space, encode=args.encode)
    with args.destination.open("xb") as stream:
        stream.write(output)
