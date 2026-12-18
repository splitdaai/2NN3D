"""Generate Rover's faceted pickup in metres, facing -Z, with four local X axles."""

import json
import math
import struct

AXLES = (("F", -1.8), ("R", 1.8))


def face(vertices, a, b, c, d=None, *, mirror=False):
    """Append a counterclockwise face and optionally its reflection across the centreline."""
    triangles = (a, b, c) if d is None else (a, b, c, a, c, d)
    vertices.extend(triangles)
    if mirror:
        vertices.extend((-x, y, z) for x, y, z in reversed(triangles))


def body():
    steel, trim, glass, white, red = [], [], [], [], []

    # Sweep the lower edge around both wheel openings. The dark inner walls stop
    # well inboard of the tyres so the front pair can turn about their centres.
    edge = [(-2.8, -0.35)]
    for _, axle in AXLES:
        edge.extend((axle + dz, y) for dz, y in (
            (-0.63, -0.35), (-0.55, -0.06), (-0.32, 0.21),
            (0.32, 0.21), (0.55, -0.06), (0.63, -0.35)))
        # A short axle housing bridges the opening from the chassis to each hub.
        housing = [(-0.40, -0.06), (-0.28, -0.06), (-0.28, 0.06), (-0.40, 0.06)]
        for (y, z), (h, w) in zip(housing, housing[1:] + housing[:1]):
            face(trim, (0.58, y, axle + z), (0.58, h, axle + w),
                 (0.95, h, axle + w), (0.95, y, axle + z), mirror=True)
    edge.append((2.8, -0.35))
    for (z, y), (w, h) in zip(edge, edge[1:]):
        a, b = (1.07, y, z), (1.07, h, w)
        c, d = (1.02, y + 0.09, z), (1.02, h + 0.09, w)
        face(steel, c, (1.02, 0.39, z), (1.02, 0.39, w), d, mirror=True)
        face(trim, a, c, d, b, mirror=True)
        face(trim, (0.58, y, z), a, b, (0.58, h, w), mirror=True)
        face(trim, (0.58, -0.41, z), (0.58, y, z), (0.58, h, w),
             (0.58, -0.41, w), mirror=True)
    face(trim, (-0.58, -0.41, -2.8), (0.58, -0.41, -2.8),
         (0.58, -0.41, 2.8), (-0.58, -0.41, 2.8))

    def rail(z, y, inset=0):
        return (1.02 - 0.32 * (y - 0.39) - inset, y, z)

    # Hood, windscreen, roof and louvred bed cover all meet at the same folded rails.
    roof = [(-2.8, 0.445), (-1.44, 0.58), (-0.24, 1.08), (1.12, 0.796), (2.8, 0.445)]
    for (z, y), (w, h), panel in zip(roof, roof[1:], (steel, glass, glass, trim)):
        a, b = rail(z, y), rail(w, h)
        c, d = rail(z, y, 0.09), rail(w, h, 0.09)
        face(steel, c, d, b, a, mirror=True)
        face(panel, (-c[0], y, z), (-d[0], h, w), d, c)
        if panel is glass:
            face(steel, rail(z, 0.39), rail(z, 0.51), rail(w, 0.51), rail(w, 0.39),
                 mirror=True)
            face(glass, rail(z, 0.51), rail(z, y - 0.05), rail(w, h - 0.05),
                 rail(w, 0.51), mirror=True)
            face(steel, rail(z, y - 0.05), a, b, rail(w, h - 0.05), mirror=True)
        else:
            face(steel, rail(z, 0.39), a, b, rail(w, 0.39), mirror=True)
    for i in range(1, 12):
        z = 1.12 + i * 0.14
        y = 0.796 - i * 0.351 / 12
        face(glass, (-0.79, y - 0.004, z), (-0.79, y + 0.008, z + 0.02),
             (0.79, y + 0.008, z + 0.02), (0.79, y - 0.004, z))
        face(trim, (-0.79, y + 0.008, z + 0.02), (-0.79, y - 0.012, z + 0.04),
             (0.79, y - 0.012, z + 0.04), (0.79, y + 0.008, z + 0.02))

    face(trim, rail(-0.10, 0.51, -0.003), rail(-0.10, 0.995, -0.003),
         rail(-0.01, 0.975, -0.003), rail(-0.01, 0.51, -0.003), mirror=True)
    for z in (-1.13, -0.05, 1.04):
        face(trim, (1.023, -0.26, z), (1.023, 0.39, z),
             (1.023, 0.39, z + 0.012), (1.023, -0.26, z + 0.012), mirror=True)

    for end, lamps in ((-1, white), (1, red)):
        def band(material, y, h, lower, upper):
            z = end * 2.8
            face(material, (-end * lower, y, z), (end * lower, y, z),
                 (end * upper, h, z), (-end * upper, h, z))

        band(trim, -0.41, -0.35, 0.58, 0.58)
        band(trim, -0.35, -0.26, 1.07, 1.02)
        band(trim, -0.26, -0.14, 1.02, 1.02)
        band(steel, -0.14, 0.24, 1.02, 1.02)
        band(trim, 0.24, 0.28, 1.02, 1.02)
        band(lamps, 0.28, 0.35, 1.02, 1.02)
        band(trim, 0.35, 0.39, 1.02, 1.02)
        band(steel, 0.39, 0.445, 1.02, rail(0, 0.445)[0])

    # A handle and a small reflector pair distinguish the tailgate in chase view.
    face(trim, (-0.16, 0.14, 2.803), (0.16, 0.14, 2.803),
         (0.16, 0.19, 2.803), (-0.16, 0.19, 2.803))
    face(red, (0.70, -0.22, 2.803), (0.95, -0.22, 2.803),
         (0.95, -0.18, 2.803), (0.74, -0.18, 2.803), mirror=True)
    return steel, trim, glass, white, red


def wheel():
    """Both hub faces carry spokes so the four pivots can share one mesh."""
    steel, tyre = [], []
    rings = [(0, 0.44), (0.105, 0.44), (0.15, 0.39), (0.15, 0.30),
             (0.13, 0.28), (0.145, 0.09)]
    for i in range(24):
        def point(x, radius, step):
            angle = math.tau * (i + step) / 24
            return x, round(radius * math.cos(angle), 6), round(radius * math.sin(angle), 6)

        spoke = steel if i % 4 == 0 else tyre
        for (x, r), (u, s), material in zip(rings, rings[1:], (tyre, tyre, tyre, steel, spoke)):
            face(material, point(x, r, 0), point(x, r, 1), point(u, s, 1), point(u, s, 0),
                 mirror=True)
        face(steel, point(0.145, 0.09, 0), point(0.145, 0.09, 1), (0.15, 0, 0), mirror=True)
    return steel, tyre


def write_truck(path):
    data = bytearray()
    views, accessors, meshes, materials = [], [], [], []
    for name, color, metal, roughness in (
            ("Steel", [0.60, 0.66, 0.72], 0.63, 0.34),
            ("Rubber", [0.027, 0.031, 0.038], 0, 0.83),
            ("Glass", [0.024, 0.065, 0.095], 0.29, 0.15),
            ("Headlights", [0.78, 0.93, 1], 0, 0.25),
            ("Taillights", [1, 0.014, 0.006], 0, 0.25)):
        pbr = {"baseColorFactor": color + [1], "metallicFactor": metal,
               "roughnessFactor": roughness}
        material = {"name": name, "pbrMetallicRoughness": pbr}
        if name in ("Headlights", "Taillights"):
            material["emissiveFactor"] = color
        materials.append(material)

    # Leave out normals for the loader to compute per triangle, preserving hard folds.
    for surfaces in (body(), wheel()):
        primitives = []
        for index, vertices in enumerate(surfaces):
            stream = b"".join(struct.pack("<3f", *p) for p in vertices)
            views.append({"buffer": 0, "byteOffset": len(data), "byteLength": len(stream)})
            data.extend(stream)
            axes = list(zip(*struct.iter_unpack("<3f", stream)))
            accessor = {"bufferView": len(views) - 1, "componentType": 5126, "type": "VEC3",
                        "count": len(vertices), "min": list(map(min, axes)),
                        "max": list(map(max, axes))}
            accessors.append(accessor)
            primitives.append({"attributes": {"POSITION": len(accessors) - 1}, "material": index})
        meshes.append({"primitives": primitives})

    nodes = [{"name": "Body", "mesh": 0, "children": [1, 2, 3, 4]}]
    for axle, z in AXLES:
        for side, x in (("L", -0.95), ("R", 0.95)):
            nodes.append({"name": axle + side, "mesh": 1, "translation": [x, -0.36, z]})
    doc = {
        "asset": {"version": "2.0", "generator": "nn3d Rover public_truck.py"},
        "scene": 0, "scenes": [{"nodes": [0]}], "nodes": nodes,
        "meshes": meshes, "materials": materials, "buffers": [{"byteLength": len(data)}],
        "bufferViews": views, "accessors": accessors,
    }
    header = json.dumps(doc, separators=(",", ":")).encode("ascii")
    header += b" " * (-len(header) % 4)
    size = 12 + 8 + len(header) + 8 + len(data)
    path.write_bytes(struct.pack("<4sII", b"glTF", 2, size)
                     + struct.pack("<I4s", len(header), b"JSON") + header
                     + struct.pack("<I4s", len(data), b"BIN\x00") + data)
