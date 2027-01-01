# Loading a glTF scene

For Meshopt or Draco geometry, [convert the model to a GLB](../tools/gltf/README.md)
before packaging. The native and browser loaders share the same decoded file.

[gltf.h](../include/nn3d/gltf.h) imports glTF 2.0 triangle meshes with opaque
metallic-roughness materials and optional PNG or JPEG textures. Use `gltf_asset_create`
for a local `.gltf` or `.glb` and its relative files. Use `gltf_asset_create_memory`
for self-contained bytes.
Both paths work headlessly. Inspect primitives with `gltf_asset_mesh` and RGBA pixels with
`gltf_asset_image`. For rendering, include [gltf_gpu.h](../include/nn3d/gltf_gpu.h).

1. With a graphics context current, call `gltf_gpu_create` once per asset. Skip this step
   for a headless scene.
2. Pass the asset to `gltf_scene_add` with a `gltf_placement_t` containing a parent index
   (or `NN_NONE`) and the upload (or `NULL`). Each instance borrows the same GPU resources.
   The loader places the default scene, falling back to the first scene or all parentless
   nodes if the file has no scenes. Multiple primitives share the first primitive's transform.
3. Call `scene_update` before reading world transforms. Both systems use +Y up.
   The [glTF front](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#coordinate-system-and-units)
   faces +Z. Rotate the parent half a turn around Y to face the engine's -Z forward.
4. Once the instances are gone, call `gltf_gpu_destroy` with the context current, then
   `gltf_asset_destroy`.

To control a named part, supply a separate `gltf_instance_t` through `placement.instance`
for each placement. After `gltf_scene_add`, call `gltf_instance_find(&instance, &ref, "hinge")`.
Keep the asset and scene alive for lookups. The first matching transform in breadth-first
order wins. Check for `GLTF_OK` and use `scene_resolve_ref` before editing the node.

`GLTF_ERR_CAPACITY` leaves the graph untouched and reports the number of slots required.
Only free slots above the parent are eligible. The loader keeps supplied tangents and
generates missing ones from UVs, accounting for the top-first image origin. Read
the frame from each vertex's `tangent` field. Each `gltf_mesh_t.maps` entry records an
image index and its colour space. Maps require untransformed `TEXCOORD_0`.
Base colour and emission use sRGB. Normal maps and packed roughness (green) and metallic
(blue) use linear data. Each image uploads once per encoding, even when several materials
share it. The glTF defaults for both roughness and metallic are one. Sparse accessors,
compressed geometry and KTX2 are unsupported.

For static level geometry, [load a JSON world](world-loader.md) to place glTF models
through your game's asset resolver.

## Blending glTF morph targets

Load one unskinned triangle primitive with one mesh node and up to eight dense targets.
Each target can supply float VEC3 offsets for position, normal or tangent on an existing
attribute. Missing weights start at zero. Node weights override mesh weights. The ordinary
mesh and static upload already include this default pose.

1. Read `morph_targets` and `morph_clips` from `gltf_asset_info`. A clip contains one STEP or
   LINEAR channel of scalar float weights. Mixed skin and weight animation is unsupported.
2. Call `gltf_morph_sample` with a clip index, time in seconds and loop flag. Sample a second
   clip on its own clock and use `gltf_morph_blend` to crossfade from zero to one. To fade
   back to the default pose, sample clip `NN_NONE`.
3. For CPU work, supply separate scratch vertices to `gltf_morph_deform`. Reuse primitive
   zero's index buffer. Each deformation starts from the authored base, expands deltas to
   match flat-shaded corners and rebuilds missing normals or tangents.
4. For rendering, call `gltf_gpu_morph` once per changed pose before drawing. It updates the
   shared vertex buffer. Use one upload per independently animated object. Pass the returned
   mesh to `scene_set_drawable` on each placement to update the bounds. Disable shadow caching
   or advance its revision whenever the shape changes. For each mirror that reflects the
   mesh, advance `planar_surface_t.revision` on every pose change, even if the bounds stay
   the same or shadow caching is off.

The [Spaceship wings](../examples/spaceship/wings.c) blend two looping clips as speed changes.

## Animating a skin

For skeletal animation the importer supports one skin and one mesh. Its primitives share
a palette. The selected scene uses one leaf mesh node and TRS joint or transform nodes.
Use four influences per vertex and STEP or LINEAR translation, rotation and scale channels.
Rotation keys can use floats or normalized signed or unsigned bytes or shorts.
The loader normalizes weights and reorders the skeleton, inverse binds, key targets and
influences together. The scene graph holds the object. The skeleton holds its joints.

1. Borrow the skeleton and a clip with `gltf_asset_skeleton` and `gltf_asset_clip`.
   Keep the asset alive. For authored data use `anim_skeleton_init` and `anim_clip_init`.
   Keep the parent-first joint, channel and key arrays alive until the last sample.
   Upload custom geometry with `mesh_upload_skin` and four weights per vertex.
2. Set `skin_nodes` and `skin_capacity` on the placement to receive one node reference
   per primitive. Reserve one local transform per joint for each pose.
3. Sample the initial pose with `anim_sample`. At each fixed step save the current pose as
   the previous pose, then call `anim_step`. Passing an `anim_motion_t` extracts joint zero's
   XZ displacement and yaw to apply once to the body, including any full loops.
   Pass NULL to keep them in the pose.
4. For a crossfade, save the displayed pose with `anim_transition_begin` and call
   `anim_transition_step` towards the live target at fixed steps. Restart from the
   currently displayed pose to interrupt a transition.
5. As in [the animated flag](../examples/rover/pennant.c), blend the fixed poses with
   `anim_blend` and the frame alpha. Call `anim_build_palette` once and supply one
   `render_skin_t` per primitive to the render pass. Both color and shadow passes use
   these matrices. Omitting the palette draws the original geometry.

The renderer reserves 16 vertex uniform vectors for the model, MVP, shadow and normal
matrices and the skin enable flag. Each joint uses four more vectors. On a minimum OpenGL ES 3.0 budget of 256
vectors this leaves 60 joints. Check `renderer.max_skin_joints` at runtime. A ceiling of 128
limits the shader's uniform array on higher-capacity hardware. Larger submissions return
`RENDER_ERR_LIMIT`. The culling sphere expands by the current palette's largest stretch
and displacement, accounting for nonuniform scale and shear.

For a [custom material](../src/gfx/README.md#ggx-materials), start with
`scene_material_default()` for a rough non-metal.

## Animated crowds

Use [crowd.h](../include/nn3d/crowd.h) for many copies of one opaque skinned mesh
playing the same loop at different phases. The [Rover flags](../examples/rover/pennant.c)
show the upload and playback lifecycle.

1. Call `anim_bake_loop(clip, samples, out)` once for a positive-duration clip with
   the mesh's joint order. Supply one local pose and one model matrix per joint as
   scratch space. The engine writes `samples * clip->skeleton.count` skin matrices
   to `out.skin` at even intervals, excluding the repeated endpoint. Pass this array
   and its matrix count to `crowd_create` on a null handle with the graphics context current.
   The RGBA32F texture uses four texels per joint and one row per sample, or 64 bytes
   per joint per frame. Both dimensions must fit the device texture limit.
   The CPU array can be released immediately.
2. Call `crowd_set_actors` with position, yaw, positive uniform scale, linear tint and
   phase in frames. Update this buffer only when placements or offsets change.
   Pass zero actors to hide the group.
3. Call `crowd_seek` with the fractional frame, for example elapsed seconds times the
   sample rate. Add the group to `render_pass_t.crowds` and set `crowd_count`.
   The vertex shader interpolates between neighbouring samples including the loop
   seam. Each visible group costs one instanced draw per view. The caller chooses
   which groups to submit. Mirrors track playback and placement changes automatically.
   Advance the mirror revision after editing borrowed textures or recycling GPU names.
4. Call `crowd_destroy` before releasing the mesh, opaque sRGB albedo or graphics context.

Crowds use instance lighting, fog and shadow receiving. Keep individual skins for
shadow casters, local lights, material maps, per-actor culling or exact joint rotations.
Linear interpolation of matrices can shorten limbs across large angular steps.
Use closely spaced samples and compare the poses against the original clip.
