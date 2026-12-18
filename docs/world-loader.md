# JSON worlds

A version 1 world describes static glTF placements. Coordinates are right-handed in metres
with +Y up. Each object refers to a model relative to the game's asset directory.

```json
{
  "version": 1,
  "objects": [
    {
      "model": "meshes/marker.glb",
      "position": [10, 0, 25],
      "rotation": [0, 0, 0, 1],
      "scale": [2, 2, 2]
    }
  ]
}
```

The model and position are required. The rotation is an XYZW quaternion and defaults to
identity. Scale is three positive numbers and defaults to one on every axis. Fields can
appear in any order. The loader rejects repeated and unknown fields. Model paths accept
ASCII letters, digits, underscore, dash, dot and slash, with lowercase `.gltf` or `.glb`.
Directory components cannot be empty or start with a dot. Use plain ASCII JSON keys and
model paths without escapes.

Use `world_read` with the source byte count and a caller-owned `world_t`. The byte count
excludes any terminating NUL. The document limit is `WORLD_JSON_BYTES`. An error reports
the zero-based byte offset, one-based line and byte column, and the zero-based object
index when applicable. Placement errors have no source line or column and use zero for both.

Use `world_place` with an initialized scene and a resolver callback. The resolver owns
loading and caching glTF assets and any optional GPU upload. Return no asset when it
cannot find a model. Objects are staged as scene roots with the glTF graph below each root.
The scene is updated only if all placements succeed. Call `scene_update` afterwards to
compute the final node matrices. Borrowed model handles must outlive the nodes.

The manifest describes scene geometry. Game-specific collision, rules and input remain
part of the game.
