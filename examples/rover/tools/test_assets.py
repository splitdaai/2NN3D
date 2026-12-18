"""Rebuild a disposable Rover client after asset-only changes, without touching the checkout."""

import argparse
import shutil
import subprocess
import tempfile
import time
from pathlib import Path

ROVER = Path(__file__).resolve().parents[1]
ENGINE = ROVER.parents[1]
EXTRA = Path("nested/extra.bin")
EXTRA_BYTES = b"added after the first build\0"
EDIT = b"\n# incremental course edit\n"
PACK = Path("textures/terrain.pack")


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def configure(root, web):
    # Consume the real engine and the game's own build rules just as an external game would.
    shutil.copytree(ROVER, root / "game", ignore=shutil.ignore_patterns("__pycache__", "build"))
    (root / "CMakeLists.txt").write_text("""\
cmake_minimum_required(VERSION 3.16)
project(asset_test LANGUAGES C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS OFF)
add_subdirectory("${ENGINE}" engine)
add_subdirectory(game)
""")
    command = ["cmake", "-S", ".", "-B", "build", f"-DENGINE={ENGINE}"]
    if web:
        command = ["emcmake", *command, "-DNN3D_ROVER_THIN=ON", "-DNN3D_ROVER_SPLIT_ASSETS=ON"]
    subprocess.run(command, cwd=root, check=True)


def build(root):
    subprocess.run(["cmake", "--build", "build", "--target", "rover", "--parallel", "4"],
                   cwd=root, check=True)


def check_native(output, assets, linked, local):
    staged = output / "assets"
    packaged = []
    for asset in assets.rglob("*"):
        if asset.is_file():
            packaged.append(asset.relative_to(assets.parent).as_posix())
            copy = staged / asset.relative_to(assets)
            require(copy.read_bytes() == asset.read_bytes(), f"stale staged asset {copy}")
    inventory = (output / "rover-replay-assets.txt").read_text(encoding="utf-8").splitlines()
    require(sorted(inventory) == sorted(packaged), "replay asset list differs from package")
    require((staged / EXTRA).exists() == (assets / EXTRA).exists(), "stale nested copy")
    require(local.read_bytes() == b"keep", "unrelated file changed")
    require((output / "rover").stat().st_mtime_ns == linked, "asset change relinked Rover")


def check_web(output, assets):
    preload = (output / "rover.data").read_bytes()
    require((assets / "course.txt").read_bytes() in preload, "stale course in preload")
    truck = (assets / "meshes/public-truck.glb").read_bytes()
    require(truck in preload, "missing or stale truck in preload")
    require((EXTRA_BYTES in preload) == (assets / EXTRA).exists(), "stale preload membership")
    require((assets / "meshes/crate-fine.obj").read_bytes() not in preload, "thin preload grew")
    pack = (assets / PACK).read_bytes()
    require(pack not in preload, "split terrain pack in preload")
    require((output / "assets" / PACK).read_bytes() == pack, "stale split terrain pack")
    manifest = output / "web_asset_manifest.js"
    require(f"roverTerrainBytes = {len(pack)};" in manifest.read_text(), "stale terrain size")


def run(root, web):
    configure(root, web)
    build(root)
    assets = root / "game/assets"
    output = root / "build/game"
    if not web:
        linked = (output / "rover").stat().st_mtime_ns
        local = output / "assets/local.txt"
        local.write_bytes(b"keep")

    def check():
        if web:
            check_web(output, assets)
        else:
            check_native(output, assets, linked, local)

    check()
    course = assets / "course.txt"
    extra = assets / EXTRA
    extra.parent.mkdir()
    edits = [(course, course.read_bytes() + EDIT), (extra, EXTRA_BYTES), (extra, None)]
    if web:
        pack = assets / PACK
        edits.append((pack, pack.read_bytes() + b"\0"))

    # Each edit must be the only input change for its rebuild. Some Make versions
    # compare timestamps in whole seconds, including generated preload inventories.
    for path, data in edits:
        time.sleep(1)
        if data is None:
            path.unlink()
        else:
            path.write_bytes(data)
        build(root)
        check()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--web", action="store_true", help="test the thin, split Emscripten build")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        run(Path(directory), args.web)
