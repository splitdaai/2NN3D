"""Write three standalone, ground-centred scenery models in metres."""

import json
import struct
from pathlib import Path


def ring(outline, y, scale=1, offset=0):
    return [(x * scale + offset, y, z * scale) for x, z in outline]


def sides(vertices, lower, upper):
    for i in range(len(lower)):
        a, b = lower[i - 1], lower[i]
        c, d = upper[i - 1], upper[i]
        vertices.extend((a, c, d, a, d, b))


def cap(vertices, edge, centre, bottom=False):
    for i in range(len(edge)):
        a, b = edge[i - 1], edge[i]
        vertices.extend((a, b, centre) if bottom else (b, a, centre))


def fir():
    bark, needles = [], []
    outline = [(1, 0), (0.7, 0.7), (0, 1), (-0.7, 0.7),
               (-1, 0), (-0.7, -0.7), (0, -1), (0.7, -0.7)]
    base = ring(outline, 0, 0.17)
    cap(bark, base, (0, 0, 0), bottom=True)
    sides(bark, base, ring(outline, 1.2, 0.12))
    for y, width, tip in ((0.85, 1.2, 3.1), (1.8, 0.95, 3.9), (2.8, 0.7, 4.8)):
        skirt = ring(outline, y, width)
        cap(needles, skirt, (0, y + 0.20, 0), bottom=True)
        cap(needles, skirt, (0, tip, 0))
    return [([0.24, 0.11, 0.04], bark), ([0.035, 0.22, 0.12], needles)]


def boulder():
    stone = []
    outline = [(1.2, -0.15), (0.82, 0.54), (0.13, 0.78), (-0.85, 0.61),
               (-1.15, 0), (-0.57, -0.68), (0.42, -0.83)]
    base = ring(outline, 0, 0.90)
    middle = ring(outline, 0.35)
    crown = ring(outline, 0.87, 0.58, -0.18)
    cap(stone, base, (0, 0, 0), bottom=True)
    sides(stone, base, middle)
    sides(stone, middle, crown)
    cap(stone, crown, (-0.32, 1.02, 0.12))
    return [([0.33, 0.31, 0.28], stone)]


def trail_post():
    wood, paint, stripe = [], [], []
    outline = [(-0.10, -0.08), (0.10, -0.08), (0.10, 0.08), (-0.10, 0.08)]
    lower = ring(outline, 0)
    cap(wood, lower, (0, 0, 0), bottom=True)
    for y, surface in ((1.0, wood), (1.06, paint), (1.22, stripe), (1.28, paint), (1.42, wood)):
        upper = ring(outline, y)
        sides(surface, lower, upper)
        lower = upper
    cap(wood, lower, (0, 1.50, 0))
    return [([0.29, 0.14, 0.06], wood), ([0.97, 0.93, 0.8], paint), ([1, 0.23, 0.01], stripe)]


def write_model(path, name, surfaces):
    data = bytearray()
    views, accessors, primitives, materials = [], [], [], []
    for index, (color, points) in enumerate(surfaces):
        stream = b"".join(struct.pack("<3f", *point) for point in points)
        views.append({"buffer": 0, "byteOffset": len(data), "byteLength": len(stream)})
        data.extend(stream)
        axes = list(zip(*struct.iter_unpack("<3f", stream)))
        accessors.append({"bufferView": index, "componentType": 5126, "type": "VEC3",
                          "count": len(points), "min": list(map(min, axes)),
                          "max": list(map(max, axes))})
        primitives.append({"attributes": {"POSITION": index}, "material": index})
        materials.append({"pbrMetallicRoughness": {"baseColorFactor": color + [1],
                                                   "metallicFactor": 0}})
    doc = {
        "asset": {"version": "2.0", "generator": "nn3d Rover public_scenery.py"},
        "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"name": name, "mesh": 0}],
        "meshes": [{"primitives": primitives}], "materials": materials,
        "buffers": [{"byteLength": len(data)}], "bufferViews": views, "accessors": accessors,
    }
    header = json.dumps(doc, separators=(",", ":")).encode("ascii")
    header += b" " * (-len(header) % 4)
    size = 12 + 8 + len(header) + 8 + len(data)
    path.write_bytes(struct.pack("<4sII", b"glTF", 2, size)
                     + struct.pack("<I4s", len(header), b"JSON") + header
                     + struct.pack("<I4s", len(data), b"BIN\x00") + data)


if __name__ == "__main__":
    meshes = Path(__file__).resolve().parents[1] / "assets" / "meshes"
    write_model(meshes / "fir.glb", "Fir", fir())
    write_model(meshes / "boulder.glb", "Boulder", boulder())
    write_model(meshes / "trail-post.glb", "TrailPost", trail_post())
