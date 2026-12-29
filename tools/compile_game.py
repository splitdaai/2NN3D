"""Compile a game's declared web assets and modules into a size-optimized release."""
import argparse
import gzip
import json
from pathlib import Path
import re
from subprocess import run
from tempfile import TemporaryDirectory

from compile_asset import compile_asset

ROOT = Path(__file__).resolve().parents[1]
MODULES = ("gltf", "instances")


def profile(directory):
    config = json.loads((directory / "release.json").read_text())
    if set(config) != {"modules", "assets"} or not isinstance(config["modules"], list):
        raise ValueError("expected modules and assets")
    if any(m not in MODULES for m in config["modules"]):
        raise ValueError("unknown module")
    if not config["assets"] or not isinstance(config["assets"], dict):
        raise ValueError("expected a nonempty asset mapping")
    root = (directory / "assets").resolve()
    for name, kind in config["assets"].items():
        if (not re.fullmatch(r"[\w.-]+(?:/[\w.-]+)*", name, re.ASCII)
                or ".." in name.split("/") or "." in name.split("/")
                or kind not in ("copy", "texture", "mesh")):
            raise ValueError(f"invalid asset {name!r}")
        path = (root / name).resolve()
        if root not in path.parents or not path.is_file():
            raise ValueError(f"invalid input {name}")
    return config


def host_reader(build):
    host = build / "host"
    run(["cmake", "-S", ROOT, "-B", host, "-DCMAKE_BUILD_TYPE=Release", "-DNN3D_HEADLESS=ON",
         "-DNN3D_BUILD_EXAMPLES=OFF", "-DNN3D_BUILD_TESTS=OFF", "-DNN3D_WITH_GLTF=OFF"],
        check=True)
    run(["cmake", "--build", host, "--target", "nn3d_asset_source"], check=True)
    return host / "nn3d_asset_source"


def output_paths(directory, build, names):
    """Resolve the complete write set before touching sources or starting a build."""
    build = build.resolve()
    if directory.resolve() in (build, *build.parents):
        raise ValueError("choose a separate build directory outside the game")
    for name in ("host", "web", "assets", "sizes.json", *("assets/" + n for n in names)):
        path = build
        for part in Path(name).parts:
            path = path / part
            if path.is_symlink():
                raise ValueError(f"refusing linked build path {path}")
    return build


def publish(path, data):
    """Replace only generated files, without writing through an existing hard link."""
    path.parent.mkdir(exist_ok=True, parents=True)
    if path.is_file() and path.read_bytes() == data:
        return
    with TemporaryDirectory(dir=path.parent) as folder:
        temp = Path(folder) / "output"
        temp.write_bytes(data)
        temp.replace(path)


def compile_game(target, build, reader):
    if not re.fullmatch(r"[a-zA-Z0-9_-]+", target):
        raise ValueError("invalid game directory")
    directory = ROOT / "examples" / target
    config = profile(directory)
    build = output_paths(directory, build, config["assets"])
    reader = reader or host_reader(build)
    stage = build / "assets"
    sizes = {}
    for name, kind in sorted(config["assets"].items()):
        data = compile_asset(reader, kind, directory / "assets" / name)
        publish(stage / name, data)
        sizes[name] = len(data)
    web = build / "web"
    flags = [f"-DNN3D_WITH_{m.upper()}=" + ("ON" if m in config["modules"] else "OFF")
             for m in MODULES]
    run(["emcmake", "cmake", "-S", ROOT, "-B", web, "-DCMAKE_BUILD_TYPE=MinSizeRel",
         "-DCMAKE_C_FLAGS_MINSIZEREL=-Oz -flto -DNDEBUG", "-DNN3D_BUILD_TESTS=OFF",
         "-DNN3D_WEB_TARGET=" + target, "-DNN3D_GAME_STAGE=" + str(stage),
         "-DNN3D_GAME_ASSETS=" + ";".join(sizes), *flags], check=True)
    run(["cmake", "--build", web, "--target", target], check=True)
    output = web / "examples" / target
    files = {}
    for ext in ("html", "js", "wasm", "data"):
        file = output / f"{target}.{ext}"
        data = file.read_bytes()
        compressed = gzip.compress(data, compresslevel=9, mtime=0)
        files[file.name] = {"raw": len(data), "gzip": len(compressed)}
    report = {"game": target, "modules": config["modules"], "assets": sizes, "files": files,
              "gzip_bytes": sum(entry["gzip"] for entry in files.values())}
    publish(build / "sizes.json", (json.dumps(report, indent=2) + "\n").encode())
    print(f"{output} · {report['gzip_bytes']:,} bytes gzip")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("game", help="example directory containing release.json")
    cli.add_argument("--build", required=True, type=Path, help="dedicated output directory")
    cli.add_argument("--reader", type=Path, help="reuse a native nn3d_asset_source executable")
    args = cli.parse_args()
    compile_game(args.game, args.build.resolve(), args.reader)
