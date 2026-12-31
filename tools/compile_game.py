"""Compile a game's declared web assets and modules into a size-optimized release."""
import argparse
import gzip
import json
from pathlib import Path
import re
from subprocess import run
from tempfile import TemporaryDirectory

from compile_asset import COUNTS, compile_asset, encode

ROOT = Path(__file__).resolve().parents[1]
MODULES = ("gltf", "instances")


def valid_path(name):
    return (isinstance(name, str) and re.fullmatch(r"[\w.-]+(?:/[\w.-]+)*", name, re.ASCII)
            and ".." not in name.split("/") and "." not in name.split("/"))


def check_input(root, name):
    if not valid_path(name):
        raise ValueError(f"invalid input {name!r}")
    path = (root / name).resolve()
    if root.resolve() not in path.parents or not path.is_file():
        raise ValueError(f"invalid input {name}")


def check_plan(directory, plan, assets):
    if not isinstance(plan, dict) or set(plan) != {"recipe", "batches"}:
        raise ValueError("expected a recipe and batches in render_plan")
    check_input(directory, plan["recipe"])
    batches = plan["batches"]
    if not plan["recipe"].endswith(".c") or not isinstance(batches, dict) or not batches:
        raise ValueError("expected a C recipe and a nonempty batch mapping")
    for name, source in batches.items():
        if not valid_path(name) or not name.endswith(".n3m") or name in assets:
            raise ValueError(f"invalid batch output {name!r}")
        check_input(directory / "assets", source)
        if assets.get(source, "mesh") != "mesh" or source in batches:
            raise ValueError(f"expected a source mesh for {name}")
    paths = set(assets) | set(batches)
    for path in paths:
        if any(parent.as_posix() in paths for parent in Path(path).parents):
            raise ValueError(f"conflicting output path {path}")


def profile(directory):
    config = json.loads((directory / "release.json").read_text())
    if (not isinstance(config, dict) or set(config) - {"target", "render_plan"} !=
            {"modules", "assets"} or not isinstance(config["modules"], list)):
        raise ValueError("expected modules and assets")
    target = config.get("target", directory.name)
    if not isinstance(target, str) or not re.fullmatch(r"[a-zA-Z0-9_][a-zA-Z0-9_-]*", target):
        raise ValueError("specify a valid executable target in release.json")
    if any(m not in MODULES for m in config["modules"]):
        raise ValueError("unknown module")
    if not config["assets"] or not isinstance(config["assets"], dict):
        raise ValueError("expected a nonempty asset mapping")
    root = (directory / "assets").resolve()
    for name, kind in config["assets"].items():
        if kind not in ("copy", "texture", "mesh"):
            raise ValueError(f"invalid asset {name!r}")
        check_input(root, name)
    if "render_plan" in config:
        check_plan(directory, config["render_plan"], config["assets"])
    return config


def host_reader(build, recipe=None):
    host = build / "host"
    run(["cmake", "-S", ROOT, "-B", host, "-DCMAKE_BUILD_TYPE=Release", "-DNN3D_HEADLESS=ON",
         "-DNN3D_BUILD_EXAMPLES=OFF", "-DNN3D_BUILD_TESTS=OFF", "-DNN3D_WITH_GLTF=OFF",
         f"-DNN3D_BATCH_RECIPE={recipe or ''}"],
        check=True)
    run(["cmake", "--build", host, "--target", "nn3d_asset_source"], check=True)
    return host / "nn3d_asset_source"


def compile_batch(reader, source, name):
    """Run the game's recipe once, then check the result with the actual runtime loader."""
    with TemporaryDirectory() as folder:
        raw = Path(folder) / "raw"
        run([reader, "batch", source, raw, name], check=True)
        buffers = raw.read_bytes()
        vertices, indices = COUNTS.unpack_from(buffers)
        payload = encode("mesh", buffers)
        packed = Path(folder) / "mesh"
        packed.write_bytes(payload)
        run([reader, "verify", packed], check=True)
        return payload, {"vertices": vertices, "indices": indices,
                         "upload_bytes": len(buffers) - COUNTS.size}


def output_paths(directory, build, names):
    """Resolve the complete write set before touching sources or starting a build."""
    build = build.resolve()
    directory = directory.resolve()
    if directory == build or directory in build.parents or build in directory.parents:
        raise ValueError("choose separate game and build directories")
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


def compile_game(game, build, reader, render_plan=False):
    example = (re.fullmatch(r"[a-zA-Z0-9_-]+", str(game))
               and (ROOT / "examples" / game / "CMakeLists.txt").is_file())
    directory = ROOT / "examples" / game if example else Path(game).resolve()
    if not (directory / "CMakeLists.txt").is_file():
        raise ValueError(f"missing CMakeLists.txt in {directory}")
    config = profile(directory)
    target = config.get("target", directory.name)
    if render_plan and ("render_plan" not in config or reader is not None):
        raise ValueError("--render-plan requires a declared plan and builds its own reader")
    plan = config["render_plan"] if render_plan else {}
    batches = plan.get("batches", {})
    build = output_paths(directory, build, [*config["assets"], *batches])
    if render_plan:
        reader = host_reader(build, directory / plan["recipe"])
    elif reader is None and any(kind != "copy" for kind in config["assets"].values()):
        reader = host_reader(build)
    stage = build / "assets"
    sizes = {}
    geometry = {}
    for name, source in sorted(batches.items()):
        data, geometry[name] = compile_batch(reader, directory / "assets" / source, name)
        publish(stage / name, data)
        sizes[name] = len(data)
    for name, kind in sorted(config["assets"].items()):
        data = compile_asset(reader, kind, directory / "assets" / name)
        publish(stage / name, data)
        sizes[name] = len(data)
    web = build / "web"
    flags = [f"-DNN3D_WITH_{m.upper()}=" + ("ON" if m in config["modules"] else "OFF")
             for m in MODULES]
    run(["emcmake", "cmake", "-S", ROOT, "-B", web, "-DCMAKE_BUILD_TYPE=MinSizeRel",
         "-DCMAKE_C_FLAGS_MINSIZEREL=-Oz -flto -DNDEBUG", "-DNN3D_BUILD_TESTS=OFF",
         f"-DNN3D_WEB_TARGET={game if example else directory}", f"-DNN3D_GAME_STAGE={stage}",
         "-DNN3D_GAME_BATCHES=" + ";".join(sorted(batches)),
         "-DNN3D_GAME_ASSETS=" + ";".join(sizes), *flags], check=True)
    run(["cmake", "--build", web, "--target", target], check=True)
    output = web / "examples" / game if example else web / "game"
    files = {}
    for ext in ("html", "js", "wasm", "data"):
        file = output / f"{target}.{ext}"
        data = file.read_bytes()
        compressed = gzip.compress(data, compresslevel=9, mtime=0)
        files[file.name] = {"raw": len(data), "gzip": len(compressed)}
    report = {"game": target, "modules": config["modules"], "assets": sizes, "files": files,
              "gzip_bytes": sum(entry["gzip"] for entry in files.values())}
    if geometry:
        report["batches"] = geometry
    publish(build / "sizes.json", (json.dumps(report, indent=2) + "\n").encode())
    print(f"{output} · {report['gzip_bytes']:,} bytes gzip")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("game", help="game directory containing release.json or an example name")
    cli.add_argument("--build", required=True, type=Path, help="dedicated output directory")
    cli.add_argument("--reader", type=Path, help="reuse a native nn3d_asset_source executable")
    cli.add_argument("--render-plan", action="store_true", help="run the trusted game mesh recipe")
    args = cli.parse_args()
    compile_game(args.game, args.build.resolve(), args.reader, args.render_plan)
