# Instanced ground cover

Use [scatter_generate](../include/nn3d/scatter.h) to fill caller-owned instance and cell arrays.
Set a seed, target density, minimum gap and scale range. Restrict placement by terrain height,
the Y component of its normal and optional exclusion circles. Each cell bounds a contiguous
range of samples, so adjacent visible cells can share one draw.

Supply those arrays, the uploaded mesh, texture and material in a `render_batch_t`. Set
`pass.batches` and `pass.batch_count` for each draw. The renderer borrows the arrays, culls
cells and shrinks instances near `max_distance_m`. Set the distance to zero to disable that limit.

For stable batches, keep one zeroed `render_resident_t` per mesh and call
`render_resident_init(&storage, &batch)` with the original CPU data. On success set
`batch.resident = &storage` and `batch.instances = NULL`. You may release the CPU records.
Keep the cell array, count and mesh live. On failure the batch can still stream.
Use `render_resident_update(&storage, first, items, count)` between draws for contiguous
edits. Maintain conservative cell bounds and advance the planar revision after edits.
Call `render_resident_deinit(&storage)` before freeing the mesh with its context current.

When the CPU mesh is available at setup, use
`render_resident_init_mesh(&storage, &cpu, items, count)` to let the resident own
both uploads. Use `storage.mesh` as the batch mesh and release only the resident.
The opaque white WebGL pass can reuse coincident positions on small repeated
meshes when all three normals of each triangle agree exactly. This keeps the
last corner for the face normal. Smooth, textured, grass, shadowed and fully lit
passes use the original geometry.

## One pose for several tinted meshes

Use `render_parts_t` for adjacent rigid parts with one material, visibility bound,
light selection and coordinate system. Start with a zeroed builder and resident.
Call `render_parts_init(&parts, total_vertices, total_indices)`, then
`render_parts_append(&parts, &mesh, tint)` for each CPU mesh in draw order.
The GPU retains the geometry, UVs, tangents and tint. Release each input after
appending it. Only one part needs to be in CPU memory at a time.

On success `render_parts_finish(&parts, &storage, &root)` transfers the buffers.
Use `storage.mesh` with `batch.resident = &storage`, a null CPU instance pointer,
one instance and a conservative cell. Use unit scale and white root tint, move
or yaw the root with `render_resident_update`, and tint the whole shape through
the material. Check each result. On failure call `render_parts_deinit(&parts)`.
Call `render_resident_deinit(&storage)` once to release the mesh and its buffers.

For grass, use [grass_init](../include/nn3d/grass.h) once with a current graphics context.
Set `grass = true`, choose `SCENE_CUTOUT` and pass wind direction, strength and elapsed seconds
in `pass.env`. Release the tuft with `grass_deinit` before closing the context. See the
[Rover example](../examples/rover/turf.c) and its [preview](../examples/rover/README.md#grass-preview).

## Streamed detail and authored foliage

For an upright scene mesh, set `scene_detail_t.wind_root_m` to the local Y of the base
and `wind_response` to a positive gain. The same wind inputs shear the drawable in
world XZ in proportion to height above the base. Author the mesh above that plane.
The queue uses the bent pose for frustum culling, shading and shadows. Distance and
detail thresholds use the rest pose so gusts cannot change levels. Views sampled at
the same time agree on motion. The scene, children, collision and replay stay unchanged.
Use `grass_upload_cards` to upload a denser tuft with a chosen number of leaf cards.
For a decoration outside simulation, call `scene_present_root` after each interpolation
with the same initially empty reference. Then set the drawable, material and detail.

To make higher detail optional, keep the **coarsest** rigid mesh on the node and attach
a [detail table](../include/nn3d/scene.h) with a [mesh cache](../include/nn3d/mesh_cache.h).
Call `scene_set_drawable` before `scene_set_detail` so the common bound can be validated.
Without a cache the original projected-radius thresholds and finest base mesh still apply.
Here is a three-level example with `cache` already initialized.

```c
scene_detail_t detail = {
    .cache = &cache, .count = 2, .max_error_px = 2, .radius_m = 1.5f,
    .levels = {{.slot = 0, .error_m = 0.02f}, {.slot = 1, .error_m = 0.08f}}
};
```

Slot 0 holds the finest mesh. Slot 1 holds a mesh within 2 cm of it. The permanent
drawable is within 8 cm. Supply the maximum local radius across all levels, including
missing ones. Each view estimates pixel error at the nearest depth of that sphere,
including scale and off-axis projection. It uses the existing five-percent hysteresis
band and falls back to the next coarser resident when a request cannot be met.

After drawing, call `render_requested_level(renderer, node_ref)` for the finest level
requested by either the main view or a mirror collected that frame. It returns
`SCENE_MAX_LODS` when neither requested a level. For a missing level, load its mesh
and pass its slot and payload size to `mesh_cache_admit`.
The caller owns scheduling, byte estimates, eviction order and device cleanup. The
budget covers admitted payloads only. On `MESH_ERR_LIMIT`, free the new upload or evict
another with `mesh_cache_evict` and release its handle before retrying. Keep permanent
meshes, upload scratch space and driver overhead in the game's own memory budget.

## Loading visible pages in the background

[mesh_stream.h](../include/nn3d/mesh_stream.h) can own the cache and schedule its uploads.
One source corresponds to one slot. Supply a loose OBJ path or an asset pack path and
entry key. Choose a residency budget that fits both a promoted page and any coarser
resident meshes still needed by this frame. Keep the coarsest drawable permanently
available outside that budget.

```c
const mesh_source_t sources[] = {
    {.path = "assets/arch.obj"},
    {.path = "assets/near.pack", .key = "arch-trim.obj"}
};
mesh_stream_t *pages = NULL;
mesh_status_t status = mesh_stream_create(&pages, sources, 2, 128 * 1024);
if (status == MESH_OK)
    detail.cache = mesh_stream_cache(pages);
```

On success attach the detail table to your presentation nodes. After each successful
`render_draw`, call `mesh_stream_step(pages, renderer, presentation, 32 * 1024)`
on the context thread. This example allows up to 32 KiB of vertex and index data
per frame. The returned frame reports uploaded and evicted bytes, pending work,
discarded results and errors. An allowance of zero pauses new reads and uploads.
The budgets exclude file bytes, decoder scratch, the permanent mesh and driver overhead.

Each stream handles one read or decode at a time, preferring lower slot numbers.
Requests combine the main and reflected views. A coarser resident stays drawable
during promotion. Unused pages are evicted between draws. Files that fail to decode
are skipped until demand drops and returns. Pages too large for the current allowance
wait until both budgets can fit them, then load again. If demand disappears, a web
fetch is aborted and late results on either platform are discarded before upload.
Call `mesh_stream_destroy` on the original context before destroying it. This joins
the native thread, so an active file read may finish during shutdown.

For moving views, call `mesh_stream_step_ahead(pages, renderer, pass, motion)` instead.
Supply the completed render pass and a `mesh_lookahead_t` with world-space camera velocity
in `velocity_mps`, a `horizon_s` between zero and one, and the usual `upload_bytes`.
The forecast translates the main view at constant velocity, keeping the current orientation,
lens and object transforms. It uses nominal screen-error thresholds without changing draw
history. Stationary views and jumps beyond the far plane distance skip prediction.

A missing page requested by the main or reflected view blocks prediction, even if
the page is too large for the current budgets. Failed requests do not block it.
The worker can prepare one extra page within the usual upload and residency limits.
It picks the lowest candidate slot. If that hint fails or exceeds a budget, the worker
skips other candidates while the same slot remains selected. The returned `frame.status`
can report a hint error even when all visible pages are ready.

New demand discards unrelated work and releases unneeded pages. A native read already
in progress may finish first. A failed prediction gets a fresh attempt if the page
becomes visible.

For Emscripten, build the optional `nn3d_mesh_worker` target and serve
`nn3d_mesh_worker.js` beside the main script. Worker URLs are same-origin and
relative to that script's directory. Each request downloads a whole OBJ or pack,
bounded by the pack file limit. Choose small independent shards. See the
[Rover example](../examples/rover/README.md#streamed-mesh-preview) for packaging.
