"""Regenerate the small geometry fixtures and the self-contained triangle."""

import base64
import json
from pathlib import Path
import struct
import zlib

HERE = Path(__file__).resolve().parent
TESTS = HERE.parents[1]
CORPUS = TESTS / "fuzz" / "corpus" / "gltf"


def encode(value):
    return json.dumps(value, separators=(",", ":")).encode()


def png_chunk(tag, payload):
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload))


def texels():
    # The upper-left texel times (0.85, 0.495, 0.51) reproduces the golden's block tint.
    # Three other colours make the wrong UV origin or an absent texture visible.
    rows = bytes([0, 255, 170, 85, 0, 0, 255, 0, 0, 255, 0, 255, 0, 0])
    header = struct.pack(">IIBBBBB", 2, 2, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header)
            + png_chunk(b"IDAT", zlib.compress(rows)) + png_chunk(b"IEND", b""))


def document(points, indices, width):
    binary = bytearray()
    for x, y, z in points:
        binary.extend(struct.pack("<5f", x, y, z, 0.25, 0.25))
    index_start = len(binary)
    for i in indices:
        binary.extend(i.to_bytes(width, "little"))
    layout = {
        "asset": {"version": "2.0"},
        "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "TEXCOORD_0": 1},
                                    "indices": 2, "material": 0}]}],
        "materials": [{"pbrMetallicRoughness": {"baseColorFactor": [0.85, 0.495, 0.51, 1],
                                                "baseColorTexture": {"index": 0}}}],
        "textures": [{"source": 0}],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "type": "VEC3", "count": len(points),
             "min": list(map(min, zip(*points))), "max": list(map(max, zip(*points)))},
            {"bufferView": 0, "componentType": 5126, "type": "VEC2", "count": len(points),
             "byteOffset": 12},
            {"bufferView": 1, "componentType": {1: 5121, 4: 5125}[width], "type": "SCALAR",
             "count": len(indices)}],
        "bufferViews": [
            {"buffer": 0, "byteLength": index_start, "byteStride": 20, "target": 34962},
            {"buffer": 0, "byteOffset": index_start, "byteLength": len(binary) - index_start,
             "target": 34963}]}
    return layout, binary


def triangles():
    doc, data = document([(0, 0, 0), (1, 0, 0), (0, 1, 0)], [0, 1, 2], 1)
    struct.pack_into("<2f", data, 32, 0.75, 0.25)
    struct.pack_into("<2f", data, 52, 0.25, 0.75)
    doc["nodes"] = [{"mesh": 0, "translation": [0, 0, 2]},
                    {"children": [0], "translation": [1, 0, 0], "scale": [1, 1, 2]}]
    doc["scenes"][0]["nodes"] = [1]
    doc["buffers"] = [{"byteLength": len(data), "uri": "data:application/octet-stream;base64,"
                       + base64.b64encode(data).decode()}]
    doc["images"] = [{"uri": "data:image/png;base64," + base64.b64encode(texels()).decode()}]
    # Shared colour and data maps need two transfer functions but only one decoded PNG.
    material = doc["materials"][0]
    material["pbrMetallicRoughness"].update(metallicFactor=0.625, roughnessFactor=0.375,
                                            metallicRoughnessTexture={"index": 0})
    material.update(normalTexture={"index": 0, "scale": 0.5},
                    occlusionTexture={"index": 0, "strength": 0.75},
                    emissiveFactor=[0.125, 0.25, 0.5], emissiveTexture={"index": 0})
    (CORPUS / "triangle.gltf").write_bytes(encode(doc) + b"\n")
    material["occlusionTexture"] = {"strength": 1.5}
    (HERE / "occlusion-no-index.gltf").write_bytes(encode(doc) + b"\n")
    material["occlusionTexture"] = {"strength": 0.5}
    packed = material["pbrMetallicRoughness"].pop("metallicRoughnessTexture")
    (HERE / "occlusion-no-maps.gltf").write_bytes(encode(doc) + b"\n")
    material["pbrMetallicRoughness"]["metallicRoughnessTexture"] = packed
    del material["occlusionTexture"]
    # Swap the UV axes. The first primitive generates a right-handed frame and
    # the second supplies its own frame without UVs to generate it from.
    struct.pack_into("<2f", data, 32, 0.25, 0.75)
    struct.pack_into("<2f", data, 52, 0.75, 0.25)
    data.extend(bytes(-len(data) % 4))
    frames = struct.pack("<7f", 0, 0, 1, 0, 1, 0, -1) * 3
    doc["bufferViews"].append({"buffer": 0, "byteOffset": len(data), "byteLength": len(frames),
                               "byteStride": 28, "target": 34962})
    data.extend(frames)
    doc["accessors"].extend([
        {"bufferView": 2, "componentType": 5126, "type": "VEC3", "count": 3},
        {"bufferView": 2, "componentType": 5126, "type": "VEC4", "count": 3, "byteOffset": 12}])
    doc["buffers"] = [{"byteLength": len(data), "uri": "pair.bin"}]
    doc["images"][0]["uri"] = "four%20texels.png"
    doc["meshes"][0]["primitives"].append({
        "attributes": {"POSITION": 0, "NORMAL": 3, "TANGENT": 4}})
    (HERE / "pair.gltf").write_text(json.dumps(doc, indent=2) + "\n")
    (HERE / "pair.bin").write_bytes(data)
    (HERE / "four texels.png").write_bytes(texels())


def morph():
    """Reorder the three corners to distinguish vertex indices from face indices."""
    doc, data = document([(0, 0, 0), (1, 0, 0), (0, 1, 0)], [2, 0, 1], 1)
    data.extend(bytes(-len(data) % 4))

    def floats(values, xyz=False):
        offset = len(data)
        data.extend(struct.pack(f"<{len(values)}f", *values))
        columns = [values[i::3] for i in range(3)] if xyz else [values]
        doc["accessors"].append(dict(bufferView=len(doc["bufferViews"]), componentType=5126,
                                     count=len(columns[0]), type="VEC3" if xyz else "SCALAR",
                                     min=list(map(min, columns)), max=list(map(max, columns))))
        doc["bufferViews"].append(dict(buffer=0, byteOffset=offset, byteLength=len(data)-offset))
        return len(doc["accessors"]) - 1

    mesh = doc["meshes"][0]
    primitive = mesh["primitives"][0]
    del primitive["material"], doc["materials"], doc["textures"]
    mesh["weights"] = [1, 0]
    doc["nodes"][0]["weights"] = [0.25, 0.5]
    lift = floats([0, 0, 0, 0, 0, 0, 0, 0, 2], True)
    extend = floats([0, 0, 0, 2, 0, 0, 0, 0, 0], True)
    primitive["targets"] = [{"POSITION": lift}, {"POSITION": extend}]
    times = floats([0, 1, 2])
    doc["animations"] = []
    for mode, values in (("LINEAR", [0, 1, 1, 0, 0, 0]), ("STEP", [0, 0, 0, 1, 1, 0])):
        sampler = dict(interpolation=mode, input=times, output=floats(values))
        channel = dict(sampler=0, target=dict(node=0, path="weights"))
        doc["animations"].append(dict(samplers=[sampler], channels=[channel]))
    uri = "data:application/octet-stream;base64," + base64.b64encode(data).decode()
    doc["buffers"] = [dict(byteLength=len(data), uri=uri)]
    (CORPUS / "morph.gltf").write_bytes(encode(doc) + b"\n")


def morph_frame(authored):
    """Tilt the U edge along (1, 1, 1). Authored tangents deliberately differ."""
    doc, data = document([(0, 0, 0), (1, 0, 0), (0, 1, 0)], [0, 1, 2], 1)
    struct.pack_into("<2f", data, 32, 0.75, 0.25)
    struct.pack_into("<2f", data, 52, 0.25, 0.75)
    data.extend(bytes(-len(data) % 4))

    def vectors(rows):
        offset = len(data)
        width = len(rows[0])
        for row in rows:
            data.extend(struct.pack(f"<{width}f", *row))
        doc["accessors"].append(dict(bufferView=len(doc["bufferViews"]), componentType=5126,
                                     count=len(rows), type=f"VEC{width}",
                                     min=list(map(min, zip(*rows))), max=list(map(max, zip(*rows)))))
        doc["bufferViews"].append(dict(buffer=0, byteOffset=offset, byteLength=len(data)-offset))
        return len(doc["accessors"]) - 1

    primitive = doc["meshes"][0]["primitives"][0]
    del primitive["material"], doc["materials"], doc["textures"]
    primitive["attributes"]["NORMAL"] = vectors([(0, 0, 1)] * 3)
    target = dict(POSITION=vectors([(0, 0, 0), (0, 1, 1), (0, 0, 0)]),
                  NORMAL=vectors([(-1, 0, 0), (0, -1, 0), (-1, 0, 1)]))
    if authored:
        primitive["attributes"]["TANGENT"] = vectors([(1, 0, 0, 1)] * 3)
        target["TANGENT"] = vectors([(0, 0, 1), (-1, 1, 1), (0, 1, 0)])
    primitive["targets"] = [target]
    uri = "data:application/octet-stream;base64," + base64.b64encode(data).decode()
    doc["buffers"] = [dict(byteLength=len(data), uri=uri)]
    name = "morph-authored.gltf" if authored else "morph-rebuilt.gltf"
    (HERE / name).write_bytes(encode(doc) + b"\n")


def named_nodes():
    """Two identical names in reverse document order and exact name-size boundaries."""
    doc = {
        "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [3]}],
        "nodes": [
            {"name": "pin", "translation": [1, 0, 0]},
            {"name": "pin", "translation": [2, 0, 0]},
            {"name": "hinge", "children": [1, 0]},
            {"name": "frame", "children": [2, 4, 5, 6, 7, 9, 10, 11]},
            {"name": "piv\u00f4t"},
            {"name": "a" * 63},
            {"name": "b" * 64},
            {"name": "port\u0000suffix"},
            {"name": "unplaced"},
            {"name": "pin-\U0001f4cd-top"},
            {"name": "lone-\ud83d"},
            {"name": "wide-\uff01\u00e9"},
        ],
    }
    (HERE / "named.gltf").write_text(json.dumps(doc, indent=2) + "\n")


def chunk(tag, data, padding):
    data += padding * (-len(data) % 4)
    return struct.pack("<I4s", len(data), tag) + data


def block():
    points, indices = [], []
    for line in (TESTS / "gpu/assets/block.obj").read_text().splitlines():
        if line.startswith("v "):
            points.append(tuple(map(float, line.split()[1:])))
        elif line.startswith("f "):
            a, b, c, d = (int(value) - 1 for value in line.split()[1:])
            indices.extend([a, b, c, a, c, d])
    doc, data = document(points, indices, 4)
    doc["images"] = [{"bufferView": 2, "mimeType": "image/png"}]
    doc["bufferViews"].append({"buffer": 0, "byteOffset": len(data), "byteLength": len(texels())})
    data.extend(texels())
    doc["buffers"] = [{"byteLength": len(data)}]
    body = chunk(b"JSON", encode(doc), b" ") + chunk(b"BIN\0", data, b"\0")
    (HERE / "block.glb").write_bytes(struct.pack("<4sII", b"glTF", 2, len(body) + 12) + body)


if __name__ == "__main__":
    triangles()
    morph()
    morph_frame(True)
    morph_frame(False)
    named_nodes()
    block()
