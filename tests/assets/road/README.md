# Test models

[RiggedSimple.glb](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/RiggedSimple) by Cesium, copyright 2017. Distributed unchanged under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). The captures show the sample with a turquoise material and a pose from its animation.

Signal.glb, Signal.blend and the checker texture are original test assets for this experiment, generated with [make.py](make.py) using Blender 5.2.2. Author splitdaai. Distributed under the repository licence. The source has its local browser path cleared. Re-export from this directory with

```
blender -b Signal.blend --python-expr "import bpy; bpy.ops.export_scene.gltf(filepath='Signal.glb',export_apply=True,export_format='GLB',export_tangents=True)"
```

The procedural fixtures are original test data under the repository licence. Run `node fixture.cjs` to rebuild them. The cycle, missing and overflow files are intentionally invalid. No Blender installation is needed for the tests.

The original hand-written mixed.gltf and first-scene.gltf fixtures test mixed skin and rigid hierarchies, default-scene selection, animation and loop motion. The negative or repair fixtures bad-times.gltf, bad-rotation.gltf and nonunit.gltf deliberately contain nonconforming data. These five additional files are under the repository licence. The generator above only recreates the earlier procedural fixtures.
