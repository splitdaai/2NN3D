"""Export the hull's two moving wing tips with a pair of looping weight tracks."""

import base64
import json
import struct
from pathlib import Path

MESHES = Path(__file__).resolve().parents[1] / "assets" / "meshes"


def export():
    points, corners = [], []
    for line in (MESHES / "hull.obj").read_text().splitlines():
        kind, *numbers = line.split()
        if kind == "v":
            points.append(tuple(map(float, numbers)))
        if kind == "f":
            corners.extend(int(index) - 1 for index in numbers)
    views, accessors, clips = [], [], []
    payload = bytearray()

    def append(values, *, xyz=False, indices=False):
        count = len(values)
        columns = list(zip(*values)) if xyz else [values]
        if xyz:
            values = [component for vertex in values for component in vertex]
        raw = struct.pack(f"<{len(values)}{'H' if indices else 'f'}", *values)
        view = len(views)
        views.append(dict(buffer=0, byteOffset=len(payload), byteLength=len(raw)))
        payload.extend(raw)
        payload.extend(bytes(-len(payload) % 4))
        accessors.append(dict(bufferView=view, count=count, type="VEC3" if xyz else "SCALAR",
                              componentType=5123 if indices else 5126,
                              min=list(map(min, columns)), max=list(map(max, columns))))
        return view

    base = append(points, xyz=True)
    targets = []
    for delta in ((0, 0.88, 0), (-0.48, 0.32, 0.68)):
        offsets = [(0, 0, 0)] * (len(points) - 2)
        x, y, z = delta
        offsets.extend([(-x, y, z), (x, y, z)])
        targets.append(dict(POSITION=append(offsets, xyz=True)))
    primitive = dict(attributes=dict(POSITION=base), targets=targets, indices=append(corners, indices=True))
    for name, duration, weights in (("hover", 1.8, [0, 0, 0.9, 0, 0, 0]),
                                    ("cruise", 0.8, [0, 1, 0.15, 1, 0, 1])):
        sampler = dict(input=append([0, duration / 2, duration]), output=append(weights))
        channel = dict(sampler=0, target=dict(node=0, path="weights"))
        clips.append(dict(name=name, samplers=[sampler], channels=[channel]))
    uri = "data:application/octet-stream;base64," + base64.b64encode(payload).decode("ascii")
    document = dict(asset=dict(version="2.0"), scene=0, scenes=[dict(nodes=[0])],
                    nodes=[dict(mesh=0)], meshes=[dict(primitives=[primitive])],
                    animations=clips, buffers=[dict(uri=uri, byteLength=len(payload))],
                    bufferViews=views, accessors=accessors)
    (MESHES / "folding.gltf").write_text(json.dumps(document, indent=2) + "\n")


if __name__ == "__main__":
    export()
