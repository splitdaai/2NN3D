"""Roundtrip actual game assets and reject malformed input before upload."""
import json
from pathlib import Path
import struct
from subprocess import run
import sys
from tempfile import TemporaryDirectory

from compile_asset import compile_asset, encode
from compile_game import ROOT, output_paths, profile, publish


def verify(reader, test, folder):
    # Uncompressed 32-bit TGA. Four colours have distinct alpha and row positions.
    image = folder / "pattern.tga"
    header = struct.pack("<BBB9xHHBB", 0, 0, 2, 32, 32, 32, 40)
    pixels = bytes(c for y in range(32) for x in range(32)
                   for c in (x % 2 * 255, y % 2 * 255, 32, (x % 2 + y % 2 * 2) * 85))
    image.write_bytes(header + pixels)
    mesh = ROOT / "examples" / "spaceship" / "assets" / "meshes" / "hull.obj"
    output = folder / "compiled"
    for kind, source in (("mesh", mesh), ("texture", image)):
        data = compile_asset(reader, kind, source)
        assert data == compile_asset(reader, kind, source)
        output.write_bytes(data)
        run([test, kind, source, output], check=True)
        raw = folder / (kind + ".raw")
        run([reader, kind, source, raw], check=True)
        assert len(data) < raw.stat().st_size
        print(kind, raw.stat().st_size - 8, "raw bytes to", len(data), "bytes")
        invalid = [data[:15], data[:-1], data + b"x", data[:-1] + bytes([data[-1] ^ 1]),
                   data[:8] + b"\xff" * 4 + data[12:]]
        if kind == "mesh":
            # Valid checksums over a bad index and a non-finite position.
            invalid += [encode(kind, raw.read_bytes()[:-4] + b"\xff" * 4),
                        encode(kind, raw.read_bytes()[:8] + b"\xff" * 4 + raw.read_bytes()[12:])]
        for sample in invalid:
            output.write_bytes(sample)
            run([test, "reject", output], check=True)
    game = folder / "game"
    game.mkdir()
    assets = game / "assets"
    assets.mkdir()
    (assets / "extra").write_text("unreferenced")
    (assets / "kept").write_text("needed")
    config = game / "release.json"
    for name in ("../compiled", "/outside", "kept;extra", "missing", "kept"):
        config.write_text(json.dumps({"modules": [], "assets": {name: "copy"}}))
        try:
            manifest = profile(game)
        except ValueError:
            assert name != "kept"
        else:
            assert manifest["assets"] == {"kept": "copy"}

    build = folder / "build"
    build.mkdir()
    (build / "assets").symlink_to(assets, target_is_directory=True)
    for bad in (game, assets, build, folder):
        try:
            output_paths(game, bad, ["kept"])
        except ValueError:
            pass
        else:
            raise AssertionError(f"accepted unsafe build path {bad}")
    assert (assets / "kept").read_text() == "needed"
    publish(build / "output", b"compiled")
    assert (build / "output").read_bytes() == b"compiled"


def verify_external(folder):
    """Build a game outside the checkout with an executable distinct from its directory."""
    game = folder / "External Game"
    build = folder / "Web Output"
    (game / "assets").mkdir(parents=True)
    (game / "assets" / "level.txt").write_bytes(b"level one")
    (game / "assets" / "unused.txt").write_bytes(b"unused")
    (game / "release.json").write_text(json.dumps({
        "target": "pilot", "modules": [], "assets": {"level.txt": "copy"}
    }))
    (game / "CMakeLists.txt").write_text("""\
if(NOT TARGET nn3d_main)
    message(FATAL_ERROR "Game would fetch a second engine")
endif()
add_executable(pilot game.c)
nn3d_web_assets(pilot level.txt)
""")
    (game / "game.c").write_text("""\
#ifndef NN3D_COMPILED_ASSETS
#error Expected a release profile
#endif
int main(void) { return 0; }
""")
    run([sys.executable, "-B", ROOT / "tools" / "compile_game.py", game.name,
         "--build", build.name], cwd=folder, check=True)
    assert (build / "web/game/pilot.data").read_bytes() == b"level one"
    sizes = json.loads((build / "sizes.json").read_text())
    assert sizes["game"] == "pilot" and sizes["assets"] == {"level.txt": 9}
    assert set(sizes["files"]) == {"pilot.html", "pilot.js", "pilot.wasm", "pilot.data"}


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        if sys.argv[1:] == ["--web"]:
            verify_external(Path(tmp))
        else:
            verify(sys.argv[1], sys.argv[2], Path(tmp))
