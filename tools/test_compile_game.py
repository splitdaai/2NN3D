"""Roundtrip actual game assets and reject malformed input before upload."""
import json
from pathlib import Path
import struct
from subprocess import CalledProcessError, run
import sys
from tempfile import TemporaryDirectory
import zlib

from compile_asset import HEADER, compile_asset, encode
from compile_game import ROOT, compile_batch, host_reader, output_paths, profile, publish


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
    verify_plan(folder)


def verify_plan(folder):
    directory = ROOT / "examples" / "spaceship"
    plan = profile(directory)["render_plan"]
    host = host_reader(folder / "native", directory / plan["recipe"])
    name = "meshes/gate.n3m"
    rail = directory / "assets" / plan["batches"][name]
    packed, stats = compile_batch(host, rail, name)
    assert stats == {"vertices": 192, "indices": 288, "upload_bytes": 10368}
    assert compile_batch(host, rail, name)[0] == packed
    # Eight rails form a hollow octagon. Their midpoints match the gate's apothem.
    magic, _, _, length, _ = HEADER.unpack_from(packed)
    assert magic == b"NN3DM001"
    start = HEADER.size + 4
    vertices = list(struct.iter_unpack("<3f36x", zlib.decompress(packed[start:start + length])))
    for i in range(8):
        points = vertices[24*i:24*(i+1)]
        center = [sum(c) / len(points) for c in zip(*points)]
        assert 8.30 < (center[0]**2 + center[1]**2)**.5 < 8.33 and abs(center[2]) < 1e-6
    game = folder / "game"
    recipe = game / "recipe.c"
    recipe.write_text("""\
#include "nn3d/mesh_batch.h"
#include "nn3d/mesh_recipe.h"

mesh_status_t game_build_mesh(mesh_cpu_t *out, const mesh_cpu_t *source, const char *name)
{
    if (!name)
        return MESH_ERR_ARG;
    scene_material_t material = scene_material_default();
    mesh_part_t part = {
        .mesh = source, .material = &material, .texture = {.id = 1}, .local = mat_identity()
    };
    size_t used = 0;
    mesh_status_t status = mesh_batch_next(out, &used, &part, 1);
    if (status == MESH_OK)
        out->indices[0] = (uint32_t)out->vertex_count;
    return status;
}
""")
    # Give each invalid plan real files so a missing input cannot mask the rejection.
    (folder / "recipe.c").write_bytes(recipe.read_bytes())
    (game / "assets" / "rail.obj").write_bytes(rail.read_bytes())
    (game / "assets" / "existing.n3m").write_bytes(packed)
    assets = {"kept": "copy", "existing.n3m": "copy"}
    for name, source, path in (("../escape.n3m", "extra", "recipe.c"),
                               ("kept/nested.n3m", "extra", "recipe.c"),
                               ("pad.n3m", "kept", "recipe.c"),
                               ("pad.n3m", "../recipe.c", "recipe.c"),
                               ("existing.n3m", "rail.obj", "recipe.c"),
                               ("pad.n3m", "rail.obj", "../recipe.c")):
        plan = {"recipe": path, "batches": {name: source}}
        config = {"modules": [], "assets": assets, "render_plan": plan}
        (game / "release.json").write_text(json.dumps(config))
        try:
            profile(game)
        except ValueError:
            continue
        raise AssertionError(f"accepted invalid batch {plan}")

    # The recipe succeeds. The runtime loader must reject its first out-of-range index.
    host = host_reader(folder / "invalid", recipe)
    try:
        compile_batch(host, game / "assets" / "rail.obj", "pad.n3m")
    except CalledProcessError as error:
        assert error.cmd[1] == "verify" and error.returncode == 1
    else:
        raise AssertionError("accepted an out-of-range batch index")


def verify_external(folder):
    """Build a game outside the checkout with an executable distinct from its directory."""
    game = folder / "External Game"
    build = folder / "Web Output"
    (game / "assets").mkdir(parents=True)
    (game / "assets" / "level.txt").write_bytes(b"level one")
    (game / "assets" / "unused.txt").write_bytes(b"unused")
    (game / "assets" / "triangle.obj").write_text("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n")
    (game / "pair.c").write_text("""\
#include "nn3d/mesh_batch.h"
#include "nn3d/mesh_recipe.h"

mesh_status_t game_build_mesh(mesh_cpu_t *out, const mesh_cpu_t *source, const char *name)
{
    if (!out || !source || !name)
        return MESH_ERR_ARG;
    scene_material_t material = scene_material_default();
    mesh_part_t parts[] = {
        {.mesh = source, .material = &material, .texture = {.id = 1}, .local = mat_identity()},
        {.mesh = source, .material = &material, .texture = {.id = 1},
         .local = mat_translate(vec_make(2, 0, 0))}
    };
    size_t used = 0;
    return mesh_batch_next(out, &used, parts, sizeof(parts) / sizeof(parts[0]));
}
""")
    (game / "release.json").write_text(json.dumps({
        "target": "pilot", "modules": [], "assets": {"level.txt": "copy"},
        "render_plan": {"recipe": "pair.c", "batches": {"pair.n3m": "triangle.obj"}}
    }))
    (game / "CMakeLists.txt").write_text("""\
if(NOT TARGET nn3d_main)
    message(FATAL_ERROR "Game would fetch a second engine")
endif()
add_executable(pilot game.c)
target_link_libraries(pilot PRIVATE nn3d_core)
nn3d_web_assets(pilot level.txt)
""")
    (game / "game.c").write_text("""\
#ifndef NN3D_COMPILED_ASSETS
#error Expected a release profile
#endif
#ifdef NN3D_RENDER_PLAN
#include "nn3d/compiled.h"
int main(void)
{
    mesh_cpu_t mesh = {0};
    if (compiled_mesh_load(&mesh, "/assets/pair.n3m") != COMPILED_OK)
        return 1;
    bool ok = mesh.index_count == 6;
    mesh_cpu_deinit(&mesh);
    return ok ? 0 : 1;
}
#else
int main(void) { return 0; }
#endif
""")
    command = [sys.executable, "-B", ROOT / "tools" / "compile_game.py", game.name,
               "--build", build.name]
    run([*command, "--render-plan"], cwd=folder, check=True)
    batch = (build / "assets" / "pair.n3m").read_bytes()
    assert (build / "web/game/pilot.data").read_bytes() == b"level one" + batch
    sizes = json.loads((build / "sizes.json").read_text())
    assert sizes["batches"]["pair.n3m"]["indices"] == 6
    assert "triangle.obj" not in sizes["assets"]
    # Turning off the plan must also remove its link inputs from a reused web build.
    run(command, cwd=folder, check=True)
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
