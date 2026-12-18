[marker.glb](marker.glb) is an unchanged copy of the
[nn3d trail marker](https://github.com/StealthDobie/2NN3D/tree/main/tests/assets/gltf)
by the nn3d contributors, distributed under the [MIT licence](../../../../LICENSE).
The [Blender source and export instructions](../../../../tests/assets/gltf/README.md)
are included with the engine fixtures.

[public-truck.glb](public-truck.glb) is an original low-poly Cybertruck model by the
nn3d contributors, distributed under the [MIT licence](../../../../LICENSE).
The [Python source](../../tools/public_truck.py) generates all geometry and materials
without external models or textures. Regenerate it from the repository root with
`python3 examples/rover/tools/gen_assets.py`.

`Body` faces −Z with its origin 0.80 m above level ground. Its direct children
`FL`, `FR`, `RL` and `RR` share a wheel mesh with a 0.44 m radius and spin about
local X. The axle spacing is 3.60 m and the track width is 1.90 m.

The standalone [fir](fir.glb), [boulder](boulder.glb) and [trail post](trail-post.glb)
are original models by the nn3d contributors under the [MIT licence](../../../../LICENSE).
Their [Python source](../../tools/public_scenery.py) creates the shapes and colours
without external inputs. Run `python3 examples/rover/tools/public_scenery.py` from the
repository root to regenerate all three. Each has one root node at ground level,
named `Fir`, `Boulder` or `TrailPost` respectively.
