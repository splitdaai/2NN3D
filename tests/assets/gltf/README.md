# glTF fixtures

[Box.glb](Box.glb) is the unmodified [Box sample](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/Box)
from the Khronos glTF Sample Assets. © 2017 Cesium. [Creative Commons Attribution 4.0 International](https://creativecommons.org/licenses/by/4.0/).
One matrix parent places a single red mesh with 24 vertices and 36 indices.

The [trail marker](marker.blend), its [binary export](marker.glb), and the generated
fixtures below are original [nn3d assets](https://github.com/StealthDobie/2NN3D/tree/main/tests/assets/gltf)
by the nn3d contributors under the [MIT licence](../../../LICENSE). The post and panel
form a hierarchy with two nodes, two meshes, seven triangle primitives and four materials.

Re-export with Blender 5.3.1 from the repository root, then copy the result into the game.

```sh
blender -b tests/assets/gltf/marker.blend --python-exit-code 1 --python tests/assets/gltf/export_marker.py
python3 examples/rover/tools/gen_assets.py
```

[make_fixtures.py](make_fixtures.py) generates the small geometry and material fixtures.

- [pair.gltf](pair.gltf) loads `pair.bin` and [four texels.png](four%20texels.png) by relative
  path. Its mirrored UVs produce a right-handed tangent frame on the first primitive. The
  second primitive supplies its own tangents.
- [triangle.gltf](../../fuzz/corpus/gltf/triangle.gltf) embeds its data in URIs. Both
  triangle fixtures use one PNG as base colour, emission, normal and packed material
  data to exercise the two texture encodings.
- [morph.gltf](../../fuzz/corpus/gltf/morph.gltf) reorders triangle indices, overrides
  mesh weights at the node and animates two shape targets with different interpolation.
- [morph-authored.gltf](morph-authored.gltf) offsets the positions, normals and tangents
  of one triangle. [morph-rebuilt.gltf](morph-rebuilt.gltf) omits the tangents so the
  importer must derive them from the posed edges and UVs.
- [occlusion-no-index.gltf](occlusion-no-index.gltf) omits the occlusion texture index
  and keeps the metallic-roughness map. [occlusion-no-maps.gltf](occlusion-no-maps.gltf)
  omits both texture references. Both exercise the importer's handling of incomplete views.
- [block.glb](block.glb) packages the [GPU occluder](../../gpu/assets/block.obj) and the
  same four texels in one file.
- [named.gltf](named.gltf) contains only transforms. The hinge lists two pins in
  reverse document order. Other names exercise JSON escapes and byte limits.

Rebuild them with
`python3 tests/assets/gltf/make_fixtures.py`. Check the exports in the
[Khronos validator](https://github.khronos.org/glTF-Validator/).

[make_rig.py](make_rig.py) generates the original triangle in `rig.gltf` and `rig.bin`.
Run `python3 tests/assets/gltf/make_rig.py` from the repository root. Its child-first skin
uses weights that deliberately sum to 0.5 to test import normalization. Four rotation
clips encode quarter turns with normalized signed and unsigned bytes and shorts. This fixture is
for the importer test only and is expected to fail glTF's unit-weight validation.

The same command builds [mapped.gltf](mapped.gltf), a normal-mapped square with U along
+Y. Each vertex blends the first and last of 60 joints. The upper edge gives the last
joint more weight. Turning that joint rotates the tangent toward the side light.
