# Geometry and visibility

## Batching static geometry

Use [mesh_batch_next](../include/nn3d/mesh_batch.h) at load time to combine rigid
parts that always move, draw and cast shadows together. Supply the CPU meshes in
draw order, each with a batch-local transform, texture and shared material pointer.
Each call consumes the first run with the same material pointer and texture ID.
Exact vertex matches share an index. UV seams, hard edges and tangent signs survive.

Start with a zeroed `mesh_cpu_t`, then call `mesh_batch_next(&cpu, &used, parts, count)`.
On success, upload `cpu` with `mesh_upload`, release it with `mesh_cpu_deinit` and use
the first part's material and texture on the node. Repeat at `parts + used` with
`count - used` remaining. The [flight course](../examples/spaceship/course.c) uploads
one eight-rail ring and places that mesh at each checkpoint.

Keep separate batches for different visibility, detail or local-light selections.
Each resulting mesh has one bound, so a larger batch can trade fewer draws for
more submitted triangles. Blended and individually animated geometry should stay
on separate nodes to preserve sorting and motion.

## Occlusion

For a large opaque surface, call [draw_capture_occluder](../include/nn3d/draw_queue.h)
after uploading its mesh. Pass the same CPU mesh and a zero-based triangle index.
The function copies that face so you can release the CPU arrays. Set its `node`
with `scene_capture_ref` after placement and pass the face to `render_pass_t.occluder`.
Capture it again if you replace the mesh. The main view skips a rigid colour
draw only when its entire bound projects inside and behind that face. A clipped
face disables the test. Shadow casters and main-view detail requests stay intact.
Reflected views skip the occlusion test. A fully hidden mirror can skip capture
and its own detail requests. Leave the pointer null to avoid the extra CPU work. See
[Spaceship](../examples/spaceship/README.md) for the opt-in hull example.

## Spatial queries

Use [spatial.h](../include/nn3d/spatial.h) for candidate queries over world-space boxes.
Supply `SPATIAL_BOXES_PER_SLOT * count` boxes to `spatial_init`. Put nearby objects
in adjacent slots where practical. Call `spatial_set` after moving each object or
pass `NULL` to remove it. Use `spatial_bounds` with matching endpoints and half
extents for a mesh, or the light radius on each axis for a point light. For a ray
segment, supply both endpoints and zero half extents. A failed update or bounds
calculation requires a direct scan until the index is valid again.

```c
for (size_t i = spatial_next(&index, query, 0); i != NN_NONE;
     i = spatial_next(&index, query, i + 1)) {
    /* Apply exact tests to slot i. Touching bounds are included. */
}
```

`physics_step` uses this index for 16 through 256 body slots. The solid solver
refits moved bodies before visiting the next pair in slot order. Dense passes
fall back to direct scans. `world.report.pair_tests` counts actual solid pair
tests. The scratch array uses 48 bytes per configured slot, capped at 12 KiB.
Trigger events and isolated player replay still use their original scans.
