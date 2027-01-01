# OpenGL renderer

The only code that includes OpenGL, always through `gl.h`. Stay inside the calls shared by OpenGL 3.3 core and OpenGL ES 3.0 so the web build works. `glsl.c` holds the built-in shader sources without a `#version` line; `shader.c` prepends the dialect.

For a stationary view, give `render_pass_t.commands` a zero-initialized `draw_commands_t`.
Keep that storage at a fixed address for the life of the recording. The first rigid
pass records the ordered draw list in the renderer's existing queue and retains the
clip transforms used for culling. An identical pass skips gathering, culling, sorting
and recomputing those transforms. Temporal draws reuse the list and apply the current
subpixel offset to the raster projection. `commands->replays` counts hits. Lighting, shadow
drawing, material uniforms and framebuffer output still run every frame.

Camera, projection, target height, shader, shadow enablement and all visible slots
(including offscreen objects) must match. A slot's generation, transform, mesh,
texture or material change forces a rebuild. Skins, detail levels, an occluder or an
uncached pass invalidate the recording. Reflections use a separate queue. Leave the
pointer null for moving views to avoid the extra per-slot storage and input comparisons.
The same option is available to core callers through `draw_view_t.commands`.

Games enable directional shadows through `render_env_t.shadow`. Set `center` in world coordinates.
The cube extends `radius_m` in both directions along each light-space axis. The 1024 × 1024 depth map
uses the same light direction as the material shader. A smaller radius concentrates the
available texels. Use a normalized depth bias to suppress self-shadowing and a strength
from zero (disabled) to one (no direct light in shadow). Outside the map, lighting is unchanged.

With a nonzero `cache_revision`, set `env.shadow.cache_regions` to restrict each stable
tile's depth work to one rectangle. It covers both the old and new projected caster
bounds. The renderer clears depth there and resubmits every overlapping caster,
including stationary geometry revealed by motion. Removed casters still contribute
their last bounds. Large changes can cover the whole tile. A moved projection or
a changed revision requires a complete tile redraw. Increment the revision after
editing mesh buffers or cutout texture contents, changing their sampling state or
recycling GPU names. Leave the revision at zero when those changes cannot be tracked.

## Clustered forward lighting

Set `pass.clustered_lights = true` with a nonempty `pass.local_lights` list to
select point and spot emitters per fragment. This covers ordinary meshes and
full-material instanced props (`appearance.lighting.light_props`). Grass, ordinary
instance lighting and crowd shading stay unchanged.

For up to `LIGHT_CLUSTER_MAX` (256) lights, each colour view projects the range
spheres into 12 × 8 tiles and 16 logarithmic eye-depth slices. Depth limits double
from 0.5 metres. The end slices include nearer and farther fragments. Each tile
stores up to 15 candidates in input order. A denser tile scans the complete list
to preserve every contribution. The shader evaluates exact distance, cone and
material response after lookup. Clusters rebuild for a reflected view with its
own projection. The mirror cache also tracks the selection mode.

The first use allocates one 112 KiB CPU table and one matching nearest-filtered
RGBA32F texture per renderer. Both persist until `render_deinit`. Large overlapping
lights can erase the benefit of tile lookup. Lists above 256 lights revert to
ordinary nearest-eight selection. A zero light count skips the atlas entirely.

## Dynamic instance uploads

Set `render_batch_t.rotate_uploads` on a streamed batch to reuse GPU storage after its
previous draw completes. Each renderer allocates up to three extra buffers on demand,
each capped at 2 MiB. Each view checks each slot at most once, with a zero timeout.
A busy slot is skipped. Oversized spans or exhausted slots use the original streaming
path for that draw. A sync failure disables rotation until renderer teardown. The default
path allocates no extra buffers. Neither path changes the instance format or draw order.

Compare `stats.stream_rotations` and `stats.stream_fallbacks` to see which path submitted
each opted-in span. Both contribute to `stats.stream_bytes`. Rotation adds fences and
attribute changes, so measure on the target device before enabling it.

## Fixed transforms with changing instance colours

With the instances module enabled, start with a zeroed `render_tints_t`. Call
`render_tints_init(&tints, items, count)` once and check for `RENDER_OK`. Keep the usual
mesh, material, texture, count and visibility cells. Set `batch.tints = &tints` and
`batch.instances = NULL`. Leave `batch.resident` null. The original array can be released.

Call `render_tints_update(&tints, first, rgb, count)` between draws with contiguous
linear `vec3_t` colours. Indices refer to the original array, including hidden cells.
One changed instance submits 12 bytes. A complete colour replacement also leaves the
20-byte transform untouched. Both buffers retain the original float precision. Read
`tints.submitted_bytes` for cumulative payload, including 32 bytes per item at setup.
Repeated draws and mirror captures add no instance uploads to `stats.stream_bytes`.
A successful update invalidates a cached planar image. Advance the mirror revision
when replacing the snapshot or changing cell data.

Keep streamed instances for moving objects. To move fixed transforms or change the
count, release the snapshot and create a new one with updated cell bounds. Call
`render_tints_deinit` while the original context is current and rebuild on restoration.

## Rigid meshlets

Use `mesh_upload_meshlets(&mesh, &cpu, max_draws)` for large indexed triangle lists
ordered by location. A meshlet spans up to 32 consecutive triangles (at most 96 vertices).
Upload retains one local bounding box per meshlet alongside the original buffers.
Release the owning handle with `mesh_deinit` after its last borrowed copy leaves use.

For each ordinary scene colour view, including planar captures, the renderer tests those
boxes against the current model-to-clip matrix. It skips only runs outside the frustum.
A budget of one trims the ends. Larger budgets up to `MESHLET_MAX_DRAWS` also skip
interior gaps, drawing through the smallest gaps when necessary. No index rewriting,
per-frame allocation or triangle reordering occurs. A shadow view still sees the full
caster. Instanced submissions and direct `mesh_draw` calls also use the whole mesh.

Inspect `renderer.stats.triangles` and `renderer.stats.draw_calls` for the tradeoff.
Meshes whose neighbours in index order are far apart may see little benefit.
Keep ordinary `mesh_upload` for such assets and `mesh_upload_skin` for animated geometry.

## Scene light and display output

Choose `TEXTURE_SRGB` for albedo or sky images. Numeric maps use `TEXTURE_LINEAR`.
Both texture loaders take this final argument. Alpha remains linear in both cases.
Use `color_linear_rgb` for scene constants authored on a display. Leave HUD colours in sRGB.

The renderer draws to RGBA16F with a depth attachment. On WebGL 2 it explicitly enables
`EXT_color_buffer_float` on the active context. If that fails it logs a note and uses linear
RGBA8, where bright values clip before the output pass. Set `render_pass_t.force_rgba8` to
exercise that path. Targets resize with the viewport and are released by `render_deinit`.

Set a white sun with `sun_color = {1, 1, 1}` and choose independent `sun_intensity`, ambient
and `sky_intensity` values. Intensities use relative linear units. Set exposure to 1 for
neutral gain. Zero produces black. The default Narkowicz ACES fit and optional minimal
AgX curve compress highlights. `RENDER_TONE_NONE` skips the curve and retains sRGB encoding.
The engine adds deterministic interleaved gradient noise below half of an 8-bit step.

## GPU particle jets

Use `particle_gpu_create` in [particle_gpu.h](../../include/nn3d/particle_gpu.h) once per
graphics context. Fill an array of `particle_jet_t` values, call `particle_gpu_set`, then
borrow the handle in `render_pass_t.particles`. Update placement and time before drawing.
Use zero jets to hide the effect. Call `particle_gpu_destroy` before releasing the context.

The GPU computes ballistic motion in the emitter frame at the supplied time, so a jet
follows its parent, even across a teleport. The stream starts full. Rewinding the clock
recreates the same pattern. Each jet submits one instanced draw of camera-facing quads,
with no per-particle uploads. Light adds in linear space after transparent geometry,
before bloom and tone mapping. Opaque depth blocks the effect. Jets do not write depth,
cast shadows or enter mirror captures. Use the CPU [emitter](../../include/nn3d/particle.h)
when gameplay needs individual particle positions.

## Scene resolution and temporal antialiasing

Leave `render_pass_t.scene_percent` at zero for full resolution. Values from 50 to 100
scale the scene and its planar capture. `quality_scene_pixels` rounds each axis up.
Projection aspect and detail selection still use the display size. The single-face occlusion
test runs only in the main view at full resolution with temporal sampling off.
Its pixel margin assumes the same projection and pixel grid for collection and
drawing. Tone mapping, post-processing and HUD output retain their requested
dimensions. Reducing scene resolution can soften fine detail. Leave adaptive
scaling off for fixed-quality comparisons.

For adaptive rendering, initialize a `quality_t` with `quality_init` and call
`render_draw_adaptive(renderer, &pass, &quality, paused)` once per frame. Set the budget
in nanoseconds and choose the scene percentage for each tier in `quality_cfg_t.scene_percent`.
A zero entry retains the pass percentage, so a game can instead select effects by
`quality.level` before each draw. Each view owns its policy.

A nonzero budget enables whole-draw timing. Leave the GPU timer free. The renderer
measures CPU submission, tracks the interval between draws and uses fresh GPU results
when available. The policy applies its decision to the next frame. Pauses, stage
profiling, cuts, failures and scene target replacements interrupt sampling, including
outstanding queries. If drawing stops entirely, call `quality_interrupt` before resuming.

Enable `temporal` independently for four-phase subpixel sampling. Keep `samples` at zero
because the resolve needs single-sample depth. FXAA can still follow it. The resolve
reprojects the previous view in linear light before tone mapping. It rejects depth
mismatches and out-of-view history, clamps colour against the current neighbourhood
and borrows one pixel of neighbouring depth along silhouettes. By default it accounts
only for camera movement.

Set `pass.motion_vectors` together with `pass.temporal` to follow opaque rigid meshes
through the history. A second pass uses the main scene depth to write screen-space
displacement and prior depth for changed meshes. It uses the actual presentation poses,
including interpolation and wind. Stationary meshes incur no additional draw. New slots,
changed meshes and nodes returning after a gap reject old samples for the first frame.
The pass uses one RGBA16UI texture (8 bytes per scene pixel), released on disable.
Switching the mode restarts history. Skinned, cutout, blended and instanced draws retain
camera-only reprojection. Transparent surfaces and disocclusion at similar depths can
still leave trails.

Enable `pass.supersample` with `pass.temporal` to spread the samples over sixteen
positions per pixel. The sequence visits every cell of a 4 by 4 grid and every
sixteenth of each axis once. It still draws one scene sample per frame. After warmup
a stationary pixel normally keeps 15/16 of the bounded history. Motion restores
the ordinary filter by 0.75 display pixels of travel per frame. Switching modes
resets history without adding render targets.

With motion vectors enabled, the renderer can verify that both the camera and
the visible rigid meshes stayed still. In that case it averages the sky along
with the surface, even when a thin edge misses every nearby sample for a phase.
After one still cycle it keeps 63/64 of the history to reduce flicker between
cycles. The usual depth and colour checks still apply to covered samples with
valid depth history. Movement or a change in the visible set ends this extra
accumulation. A time step on an animated row ends it even with the camera and
anchor fixed. Skinned, blended, cutout, instanced, particle and collider draws
prevent it. A paused row can still accumulate samples.

When you edit vertices in place, advance `mesh_t.vertex_revision` and rebind
every copy with `scene_set_drawable` before rendering. `gltf_gpu_morph` advances
the revision for you. A new revision ends the still view even if the vertex
array and transform are unchanged. For abrupt
lighting or material changes, set `reset_history` on the affected frame.

Each renderer tracks one view and allocates two display-sized colour histories on first
use. Together these cost 16 bytes per display pixel in RGBA16F or 8 in RGBA8. A sampleable
depth texture replaces the scene depth renderbuffer. Disabling temporal rendering frees
both histories. Changing the camera node, clipping planes, scene size, display size
or target format starts fresh, as does a failed draw. Set `reset_history` for one frame
on teleports, camera cuts, scene replacement and long pauses. That frame is unjittered.

## Procedural rows

Set `scene_detail_t.repeat` on an opaque or cutout drawable and supply simulation seconds
in `render_pass_t.time_s`. The first mesh stays at its local origin. Each later copy
adds its index times `step_m`, then moves along `excursion_m` with a sine wave.
`speed_rad_s` controls temporal phase and `stride_rad` separates neighbouring copies.
All distances are in local metres before the node transform. Pass the same time for
all views. A zero excursion gives a static row. A zero count restores the usual mesh.

Each row uses one instanced draw per submitted pass, including cutout and opaque
shadows. The shader reads two constant vertex attributes and derives each offset
from the instance index. There is no transform buffer to stream. The row shares
one conservative sphere, light selection and LOD. Distance limits still apply at
the anchor. Split long runs if culling is too coarse. A row refreshes shadow tiles
it touches, even when paused. Active rows require `NN3D_WITH_INSTANCES`.

## Specular probes and baked occlusion

Pass a live skybox in `render_pass_t.reflection_probe` and set `env.reflection_strength`
to mix its radiance into GGX specular. The probe can also be the visible skybox. A missing
probe or zero strength keeps the flat or daylight specular term. Reflections sample the
cubemap along the view reflection vector, with roughness selecting a blurrier mip. This
models distant environments without rendering the scene into a probe every frame.

For image-based lighting, call `skybox_prepare_lighting(&sky)` once after loading the
sky and before the first frame. Pass that sky as the reflection probe as above.
The GPU builds five GGX radiance levels from 128 to 8 pixels per face, plus a 64 by 64
split-sum response table for correlated Smith visibility and Schlick Fresnel. The final
level also supplies cosine-weighted diffuse light along the mapped normal. The maps use
about 528 KiB of texels per prepared sky. Sky images are LDR, sampled in linear light.
Rebuild after context loss. `skybox_deinit` releases the maps with the source.

On GGX surfaces, `reflection_strength` fades from the ordinary ambient and specular
terms to the filtered sky and response. Both follow `sky_intensity`. Sun, local lights,
indirect bounce, emission, unlit surfaces and the background still use their own inputs.
A missing probe or zero blend disables the effect. Unprepared probes retain their
original reflection-only behaviour.

For packed linear RGB maps, set the material's `occlusion_strength` to apply red as baked
ambient occlusion. Green remains roughness and blue remains metallic. The red channel
only changes indirect diffuse and specular light. glTF uses this path when the occlusion
and metallic-roughness properties name the same texture and base UV set.

## Depth pyramid

For views with large foreground walls, keep one zero-initialized
[`depth_pyramid_t`](../../include/nn3d/depth.h) in game storage. For each of up to four
opaque nodes, call `depth_capture(&pyramid.sources[i], mesh, &cpu)` after uploading the
mesh. Bind `pyramid.sources[i].node` using `scene_capture_ref` after placing the node.
The capture copies the first 32 triangles in draw order. Release the CPU mesh as usual.
Recapture whenever replacing an upload, including after graphics context loss. Use the
original immutable triangle list. Large flat faces work best.

Set `pass.depth_pyramid = &pyramid` for the main colour view. Each draw projects current
faces into a 64 × 64 grid on the CPU, with a pixel inset on the outer edges. Adjacent
ABC and ACD triangles can fill their shared diagonal when they form a convex quad.
Only fully covered cells contribute. Each parent stores the farthest depth of four
children. A draw is skipped only when every cell covering its entire projected bound
is closer. Read `pyramid.hidden` for the number of colour draws saved.

Cutouts, blended surfaces, meshes with detail levels, animated skins and clipped faces
cannot supply coverage. Reflections and shadows keep their independent submissions.
The filter uses no previous-frame depth or device readback. Leave the pointer NULL for
open views where the CPU cost outweighs the saved draws.

## Procedural terrain grain

For a ground mesh, set `material.grain = (scene_grain_t){.cell_m = 0.0625f, .strength = 0.6f}`
before calling `scene_set_material`. Cell size is in metres, from 0.001 to 1024.
Strength ranges from zero (default, disabled) to one. The shader varies linear albedo
and the shading normal together. It adds no maps, geometry, draw calls or collision detail.
It works on Lambert and GGX meshes and on props with `lighting.light_props` enabled.
Grass and the lightweight prop shader skip this effect.

Two layers of smooth noise repeat every 4096 cells in absolute XZ. Each fades between
five and two pixels per cell, including at grazing angles. The projection suits horizontal
surfaces and stretches on steep walls. Keep local positions within 131072 cells via
`scene_rebase` for full precision. Relief fades out by 262144 cells from the local origin.

## Planar reflections

To reflect the scene on one flat mesh, give the renderer a live node reference, a
point and unit normal in the mesh's local coordinates. The normal faces the reflective
side. The plane follows the node's world transform, which must be invertible.
For a mesh with a local plane at y = 0 and an existing `nn_ref_t floor_node`, use

```c
planar_surface_t mirror = {
    .node = floor_node, .point = {0, 0, 0}, .normal = {0, 1, 0}, .strength = 0.8f
};
pass.planar = &mirror;
```

Keep the descriptor alive through `render_draw`. Only the selected node mixes the
linear image into its shaded material. A NULL descriptor or zero strength disables
the effect and releases its target. A hidden or back-facing receiver retains its target
and capture for the next visibility check. Specular probes remain independent. The capture
uses the scene's colour format and drawable size, its own depth buffer and LOD history,
and the main view's shadows. It omits the receiver, geometry behind the plane, debug
lines, post effects and HUD. The mirror uses one sample per pixel at every preset.

Quality (default) allows 0.35 pixels of corner motion and Performance allows 0.75.
Small turns reproject world points through the last capture's matrix. Motion accumulates
against that capture, including the small drift of fitted shadow grids.
`PLANAR_ULTRA` redraws on every visible draw. Translation, a
changed projection, plane or target, changes to reflected drawables, palettes, lighting
or wind also trigger a new capture. Advance `mirror.revision` when changing instance
arrays, cell data, the contents behind an existing GPU handle, or other external input.
The renderer compares revisions for inequality, so unsigned wraparound is safe.
Read `renderer.planar.captures` to count completed captures.

### Hybrid reflections

Set `pass.hybrid_reflections = true` alongside `pass.planar` to trace the shading
normal, including normal maps and water ripples. The renderer saves the opaque
scene before drawing the receiver or any blended mesh. The extra scene-sized target
holds linear colour in the scene format and 24-bit depth. Both attachments are
copied together, resolving MSAA if enabled. The receiver never samples its own
draw target. Blended draws keep their relative order.

The shader tests up to 32 points over 48 metres and refines the first depth crossing
six times. Rays toward the camera, off-screen samples and foreground discontinuities
fall back to the saved plane. Hits fade near the image boundary and distance limit.
The plane fades into the reflection probe or sky ambient where its projected image
ends or the shading normal departs from the plane. Screen rays only see the first
opaque layer and can miss thin geometry. The ordinary planar path remains preferable
for a perfectly flat mirror or when the extra copy and ray tracing cost too much.

To link the receiver during loading, call `render_prepare` with both `pass.planar` and
`pass.hybrid_reflections` set. Otherwise it compiles on first visible use. Clearing the flag,
removing the plane or setting its strength to zero releases the additional target on the next
draw.

## Proxy lighting

Use up to eight opaque spheres per scene to approximate large coloured or glowing objects.
Supply their world-space centres, radii, linear albedo and emission explicitly. The renderer
does not extract geometry from meshes. Keep the bake and current proxies separate to avoid
counting the same diffuse source twice.

```c
indirect_scene_t fixed = {
    .count = 1, .spheres = {{.center = {-1, 2, 0}, .radius_m = 0.7f, .emission = {2, 1, 0}}}
};
indirect_bake_t grid = {.center = {0, 1, 0}, .spacing_m = 2};
indirect_field_t field;
if (indirect_bake(&field, &fixed, grid) == INDIRECT_OK) {
    indirect_t light = {
        .baked = 1, .field = &field, .live = 0.5f, .reflection = 1,
        .scene = {.count = 1, .spheres = {
            {.center = {1, 1, 0}, .radius_m = 0.5f, .albedo = {0.2f, 0.5f, 1}}
        }}
    };
    pass.indirect = &light;
    status = render_draw(&renderer, &pass);
    pass.indirect = NULL;
}
```

Keep the field alive across draws. Bake once on the CPU after authoring the static scene.
Each of the 27 probes traces 512 directions, storing the mean and first directional terms
of the nearest hits. Supply `grid.light_dir` and `grid.sun` to bake reflected sunlight as
well as emission. Meshes interpolate between neighbouring probes and fade out over one
additional spacing beyond the grid. This low-frequency approximation can leak across walls.

For a moving sphere set `attached = true` and capture its `node` once with
`scene_capture_ref`. Each draw transforms its local centre through the presentation graph.
The radius stays in metres. Missing or stale nodes contribute nothing. For a static bake,
use world-space spheres or call `indirect_resolve` first.

For changing diffuse light, keep a zero-initialized `indirect_probes_t probes` across
frames. Supply a world-space `indirect_source_t` with the grid and proxies above
plus up to four point or spot lights. Each ray picks the nearest surface and adds
its emission and diffuse response to the sun and unshadowed lamps. A white lamp
near a red surface adds red light to nearby meshes. Use the existing field slot
after the first sweep. Update the `light_t work_lamp` position before each draw.
With three probes per draw a sweep takes nine draws.

```c
indirect_source_t source = {
    .grid = grid, .scene = {.count = 1, .spheres = {
        {.center = {1, 1, 0}, .radius_m = 0.5f, .albedo.x = 1}
    }},
    .light_count = 1, .lights = {work_lamp}
};
indirect_t light = {0};
if (indirect_refresh(&probes, &source, 3) == INDIRECT_OK && probes.field.spacing_m > 0) {
    light.baked = 1;
    light.field = &probes.field;
}
pass.indirect = &light;
status = render_draw(&renderer, &pass);
pass.indirect = NULL;
```

Keep the source and cache separate. Each sweep freezes its inputs and publishes
all 27 probes together, so a change during a sweep can take almost two sweeps
to appear. Unchanged inputs skip further tracing. A zero budget pauses work.
Moving or resizing the grid invalidates both fields on the next nonzero budget.
Keep the grid fixed or move it in coarse steps. With a partial budget, following a
moving object every frame restarts each sweep before it can publish.
Clear the cache for camera cuts. Disable the baked contribution while spacing is
zero. The same interpolation, fade and receiver restrictions apply as for a bake.

Live diffuse uses each sphere's projected
area, emission and sunlit surface facing the receiver. It ignores occlusion between proxies.
For GGX, a single reflected ray picks the nearest sphere and blends its radiance with the
ordinary sky or cubemap. Misses and fully rough surfaces keep the original specular term.
The live effects respond to the current sun and exclude point lights, spots and shadow maps.
Only individually drawn meshes receive these effects. All three strengths accept 0 to 1.
Leave `pass.indirect` NULL for the original lighting.

When caching a view, include `indirect_revision` of the resolved lighting alongside the ordinary
environment and camera inputs. It tracks changes to active controls, proxy values and
baked coefficients, including a rebake into the same storage.

## Optional startup calibration

Call `render_calibrate` during loading with the drawable size, a callback for a frozen
game frame, and a `calibration_report_t`. The callback draws the complete scene and any
overlays to the default framebuffer. Keep the camera, assets, clock and simulation fixed.
Leave timer queries off and do not swap. Draw a fresh frame before presenting because
the trials replace the back buffer and renderer statistics.

The default uses indexed draws and replaces the HUD and collider buffer on each upload.
One alternative submits ordinary indexed meshes through a one-instance draw. Another
reuses the HUD and collider storage with subdata updates when the new vertices fit.
These use core GL 3.3 and WebGL 2 calls. Both alternatives preserve geometry, order,
shaders, resolution, samples and effects. Only one can be selected.

Each of the three paths gets one warmup and six measured frames. All six submission
orders run once, balancing each path across early, middle and late slots. Measurements use host wall time
through synchronous RGBA readback, including the transfer cost. They do not require a
GPU timer extension or measure GPU time in isolation. Every byte must match the first
image. A candidate must actually use its alternative in each measured frame and save
more than 5% and 100 microseconds in every pair. The lowest qualifying total wins.
Check `elapsed_ns[path][round]` for the samples. Zero marks a missing or unused sample.

The trial stops between frames after 250 ms. It cannot interrupt a driver call or the
game callback. Two temporary RGBA images require at most 28.125 MiB. Drawables over
3,686,400 pixels or 4,096 pixels on either axis skip the trial. An invalid clock, failed
draw, device error, mismatched image, incomplete run or lack of a clear win keeps the
default. A choice lasts for the current renderer until recalibration or teardown. Pick
a representative frame since a single pose cannot predict every scene.

## Edge and texture filtering

Set `render_pass_t.samples` to 0 (default), `RENDER_MSAA_2X` or `RENDER_MSAA_4X`.
Only the offscreen scene requests multisampling. Check `renderer_t.scene_samples`
after drawing for the actual count. WebGL can round two up to four, or return zero
if the colour and depth formats share no count. The renderer resolves in linear
light before bloom, so a partially covered bright highlight can still approach white.

Set `pass.fxaa` to filter edges after display mapping. The output timer includes FXAA.
Both edge filters can run together. Game effects and the HUD follow them.

For detail at shallow angles, call `texture_set_anisotropy(texture, 8)` on a mipmapped
2D texture and read the applied value with `texture_anisotropy(texture)`. The request
is capped at `texture_anisotropy_limit()`, which returns one without extension support.
Set zero or one to restore ordinary trilinear filtering.

## Bloom and game effects

The order is scene, MSAA resolve, linear bloom, exposure and display mapping, FXAA,
game stages, then HUD. Set `env.bloom_strength` between zero and one. Try 0.05 for a subtle glow.
Zero skips bloom completely. A scene in RGBA8 also skips it. The first float-capable
request builds two programs. Five 13-tap downsample levels use Karis weights at the
first level only. Five tent-filter upsample draws average the levels and mix the result
into the full-resolution scene. There is no brightness cutoff.

Build each game fragment shader with render_post_init. The inputs are sampler2D u_scene
in display-referred sRGB, vec2 u_resolution in output pixels and float u_time in seconds
from pass.time_s. The normalized coordinate in vec2 v_uv starts at bottom left. Use
textureSize(u_scene, 0) to read the source dimensions. Write an out vec4. Release each
program with render_post_deinit before destroying the context.

To overlap compilation with loading, start with a zeroed `render_post_t`. Call
`render_post_submit` with the effect source, then release the source. On success, call
`render_post_poll` once per frame. While it returns `RENDER_PENDING`, keep the previous
effect active or continue loading. Use the new effect only after `RENDER_OK`. Compiler
errors release the pending resources. Cancel an unfinished effect with `render_post_deinit`.

Custom programs use `shader_job_submit` on a zeroed `shader_job_t`, then
`shader_job_poll` with an empty `shader_t`. Success transfers the linked program to
that handle. `SHADER_PENDING` leaves both handles intact. Submit, poll and cancel
(`shader_job_deinit`) on the same current GL context. Resubmit after context restoration.

WebGL uses `KHR_parallel_shader_compile`. Desktop GL accepts the KHR or ARB variant.
These let the driver report completion before the renderer asks for link status or
uniform locations. The driver chooses how much work runs in parallel. Without either
extension the first poll may block until the link finishes. The original synchronous
functions remain available.

Pass a borrowed array of up to RENDER_GAME_STAGES entries in pass.stages and set
pass.stage_count. Each entry chooses a program, an input and a positive integer divisor.
RENDER_PREVIOUS samples the preceding result. RENDER_DISPLAY samples the display image
after any FXAA and before game effects. Viewport dimensions divide by the divisor,
rounding up. The optional pass.post runs last at full size and samples the preceding
result. Without it the last array entry must have divisor one. The renderer reuses
intermediate targets by size and format. It owns their GL names until replacement
or render_deinit.

For an effect with two inputs, declare an active `uniform sampler2D u_stage` in its
fragment shader and set `secondary` to an earlier stage number, counting from one.
The usual `u_scene` input still selects the previous result or the display. To compare
the original display with a grayscale version, render grayscale in the first stage.
The second stage samples the display through `u_scene` and the grayscale result through
`u_stage`.

```c
const render_stage_t effects[] = {
    {.program = &grayscale, .divisor = 1},
    {.program = &comparison, .input = RENDER_DISPLAY, .divisor = 1, .secondary = 1}
};
pass.stages = effects;
pass.stage_count = sizeof(effects) / sizeof(effects[0]);
```

Leave `secondary` zero when the shader has no active `u_stage`. The optional final
`pass.post` shorthand accepts only the primary input. A missing producer, forward
reference or sampler mismatch rejects the entire draw before any GPU work.

The renderer compiles the game effects from the final image backwards. It validates
every declaration, but requests a target and draws only when a later pass reads the
result or it is the final output. A shared producer runs once. Each shader must write
every output pixel. The graph leaves the caller's array unchanged and preserves the
scene, bloom, display, FXAA and HUD order.

Set `pass.reuse_stage_targets` when each effect overwrites every pixel in its output.
The renderer can then write to a matching RGBA8 target after its last read in the
same frame. A later `RENDER_DISPLAY` read keeps the display image live. A `secondary`
input keeps its producer's texture live through the last stage that samples it. FXAA and
four full-size game stages followed by `pass.post` need two RGBA8 images in place
of six when each stage reads its predecessor. Bloom retains its own float targets.
`renderer.pool_used` counts active physical slots, excluding the output mapper's
`post_target`. A successful setup releases idle pool entries, so leave reuse off
if the chain changes frequently and keeping spare attachments is preferable.

Set pass.measure_stages to query elapsed GPU time for bloom, output and the game effects
together as three independent groups. This takes precedence over measure_gpu because
elapsed queries cannot nest. The fifth profiler row shows the last completed results
in milliseconds and N/A when unavailable. Leave both flags off during external queries.

## Draw tracing

Configure with `-DNN3D_DRAW_TRACE=ON` and set `renderer.trace.enabled = true` after
`render_init`. The default build omits the storage and hooks. In a diagnostic build the
renderer owns a fixed trace and at most one extra elapsed-time query. Read the trace after
a successful `render_draw`. It covers that call's submissions, excluding the separate HUD.
Call `render_trace_print(&renderer.trace)` to print the CPU, upload and sampled GPU
peaks to stdout without clearing them.

- `draws[0..count)` holds the first 64 submissions of the latest view. A frame is one view.
  Draw and frame IDs start at one. Each record identifies its pass and GL program name.
  Mesh draws also identify the mesh VAO and the node's slot and generation. Resolve the
  reference before reuse. For instancing the VAO identifies the source mesh.
- `omitted` counts later draws. They still contribute to `worst_submit`, `largest_stream`
  and `programs[0..program_count)`. These peaks and totals span traced views for the
  renderer's lifetime unless you set `trace.reset = true`. The next view starts a new
  reporting window and drops outstanding samples without restarting the draw rotation.
  The first 16 program names get totals. `ungrouped_draws` counts other submissions.
  Reusing a GL program name combines its totals.
- `submit_ns` measures host time around the draw and any associated buffer stream.
  `stream_bytes` covers instance and collider uploads counted by the renderer. Initial
  asset uploads, texture transfers, uniforms and driver-internal copies are outside it.
- With both pass timing flags off the renderer rotates a nonblocking GPU query through
  the draw list, sampling at most one submission per view. The next draw stays eligible
  across shorter views, even beyond the 64 stored draws. The rotation restarts at draw
  one after four consecutive sampling views fall short of the target. `completed.draw` is zero
  until a fresh result arrives. Use its original IDs and `gpu_ns`, or inspect `worst_gpu`
  for the peak sample. Program GPU totals include only `gpu_samples` completed draws.
  Unsampled draws can still contain spikes. Diagnostic timing itself can perturb costs.
- Set `trace.cpu_only` during external elapsed queries. Unsupported timers and views with
  `measure_gpu` or `measure_stages` still record CPU time and bytes. Pausing the trace or
  switching timing modes discards any pending draw result. A WebGL disjoint event also
  invalidates pending intervals. Previously completed peaks remain available.

## Schedule optional GPU work

Set `pass.measure_gpu` on a single-view frame. After its required draws, call
[`gpu_schedule_begin`](../../include/nn3d/gpu_schedule.h) once with the renderer's
current stats, elapsed CPU work and your budget minus a safety margin, in nanoseconds.
Start with a zeroed schedule. Reserve each optional task in priority order with
`gpu_schedule_claim`. Submit it only on `GPU_SCHEDULE_OK`. A deferred task spends
nothing, so a smaller one can still run. Required work bypasses this budget.

A fresh whole-draw timer result can arrive several frames late. The scheduler charges
the sum of CPU work and GPU time, even if they overlapped. It takes the smaller of
two successive headroom estimates. Cached results grant nothing. CPU pressure can
reduce the next grant while a query is pending. Unsupported, disjoint or stage-only
measurements clear the history. Pass a zero limit on interruptions. No call waits
for a timer, changes render quality or measures the optional tasks themselves.

## Scene inspection

Keep a zeroed `inspector_t` per view. After a successful `render_draw`, call
`render_draw_inspector(renderer, &inspector, &pass, INSPECTOR_STAY)` before swapping.
Pass `INSPECTOR_NEXT` or `INSPECTOR_PREVIOUS` once per selection edge. Skip the call
to hide it. The overlay uses ordinary HUD submissions, counted separately from scene
draws. No GPU readback or extra scene draw is required.

The marker tracks the selected mesh origin. The panel reports the node, parent, world
metres, main queue membership and triangle count for the selected mesh level. A caster
is eligible for shadow drawing even if a cached map needs no redraw. The last row counts
draws and triangles for the whole frame. The chip shows the linear tint encoded for
display, before texture, lighting or tone mapping. Material values are the node inputs.
The texture number is a handle in this context.

Call `inspector_sample` directly for a headless snapshot. Supply the unchanged scene
and its collected queue. Selection includes hidden and culled mesh nodes, skips empty
slots, wraps in slot order and starts fresh after removal or scene reset. Empty scenes
clear the reference and draw no overlay. Instance batches outside the scene graph are
included only in frame totals.

## GGX materials

Start with `scene_material_default()` and assign the result with `scene_set_material`.
The default is a rough white non-metal. A tint-only initializer keeps Lambert shading.
For a custom indexed mesh, split mirrored UV seams and call `mesh_cpu_tangents` before
upload. The OBJ, glTF and terrain builders already supply tangent frames.

Set `pass.specialize_materials = true` to select a fragment program for visible scene
meshes that all use Lambert or all use GGX with scalar parameters. Base colour textures
and scalar emission still work. Mixed queues, local lights, and normal, emissive or
metallic-roughness maps keep the usual program. Instance and crowd shaders are unchanged.

The renderer checks each view separately and keeps draw order intact. Call `render_prepare`
with the flag set to link both extra programs before gameplay. Otherwise each links on
first use. A failed link falls back to the usual program until renderer reinitialization.
The extra scan and first-use cost vary by scene and device. Compare with the flag off
and check `renderer.mesh_program` after a draw to see which program the main view used.

Use a base colour texture in `TEXTURE_SRGB` and a linear RGB tint. Set `metallic` and
`roughness` from zero to one. A packed `TEXTURE_LINEAR` map multiplies the factors by
blue and green respectively. Set both factors to one to use the packed values directly.
The shader clamps perceptual roughness to 0.089 to reduce specular aliasing. Direct light
uses GGX with height-correlated Smith visibility and Schlick Fresnel.

For a varnished or glazed surface, set a GGX material's `clearcoat` weight and
`clearcoat_roughness` independently of its base roughness. Both take values in [0, 1].
The second GGX lobe uses the same normal with 4% reflectance at normal incidence.
Its Fresnel weight attenuates the base layer, including emission, so the two finishes
share the incoming light. The coat reflects the sky or reflection probe. Local sphere
proxies contribute to the base layer only.

Set `transmission` in [0, 1] to replace some or all of the dielectric diffuse component
with light from the refracted view ray. This uses an air-to-glass index ratio of 1/1.5,
the base tint and roughness, and the same environment and optional local sphere proxies
as reflections. A missing probe uses the sky colour or the daylight gradient. Metals
retain their original reflections. Transmission leaves coverage, depth writes and shadow
casting unchanged. It does not trace other scene triangles or simulate thickness.

The glTF importer reads the scalar factors in `KHR_materials_clearcoat` and
`KHR_materials_transmission` on opaque primitives. A texture on either extension
disables that layer if optional or returns `GLTF_ERR_UNSUPPORTED` if required.

Without daylight, set `env.ambient` for diffuse light and `env.sky_ambient` for the flat
specular contribution. With `pass.daylight` set, both use the ground and zenith colours
blended according to the mapped normal. Adjust `env.sky_intensity` to scale both together
with the sky. Emission stays independent of light and shadow.

For clear-air scattering, sample `daylight_atmosphere(&day, air)` each time the eye
altitude or sunlight changes. On success, set `pass.daylight = &day` for that view.
Supply a unit direction **toward** the sun, unattenuated linear intensity, eye altitude
above sea level in metres (0 to 80,000) and vertical aerosol optical depth at sea level
(0 to 1). 0.055 gives light haze. Keep `env.sky_intensity` at 1 for the
default scattering gain. Zero optics, including a sample from `daylight_sample`, keeps
the authored sky and material fog.

This mode replaces material fog with single scattering on surfaces that receive fog.
The sky and finite sight lines share Rayleigh and aerosol optical depths, with scale
heights of 8 km and 1.2 km. The phase functions use the angle to the sun. The shader
uses the observer's solar transmission along each ray and limits downward paths to
the tangent air mass. This approximates a locally level landscape. It omits clouds,
multiple scattering and twilight. The existing sunrise fade still applies. The ambient
hemispheres approximate diffuse skylight. No scattering textures or extra passes are
required.

Supply a tangent-space normal map in `TEXTURE_LINEAR`. A flat texel is (128, 128, 255).
`normal_scale` scales the X and Y components, with zero restoring the mesh normal.
For emission, set a linear `emissive` colour and a positive `emissive_strength`. An
optional `TEXTURE_SRGB` emissive map multiplies the result, including in shadow.
The scene borrows all texture handles. Keep them live until the material is removed.

## Optional browser instance backend

The Emscripten target `nn3d_web_instances` exposes the
[web_instances API](../../include/nn3d/web_instances.h). It renders opaque white-albedo
batches with directional light, ambient light and per-instance tint.
It clears a dedicated canvas and writes linear colour directly. The normal renderer
continues to handle textured materials, grass, shadows, post-processing and HUDs.

Link the target, copy `web_instances.mjs` and `web_instances.wgsl` beside each other
and import `attachInstanceDevice` from the module. Use a secure origin or localhost.

```js
import {attachInstanceDevice} from './web_instances.mjs';
const device = await attachInstanceDevice(engine, canvas, {webgpu:true});
console.log(device.backend);
```

The default is WebGL 2. An unavailable adapter, device or pipeline falls back to the
engine's WebGL 2 instance renderer before acquiring a WebGPU canvas. Each module owns
one device. Create batches after attachment and use `web_instances_update` between draws.
Destroy every batch before calling `device.close()`. If a device is lost after attachment,
draws fail and the host must recreate the device and batches on a fresh canvas.

Call `web_instances_draw` for one mesh or `web_instances_draw_many` to clear once and
share a depth buffer across up to 1024 live batches. Both backends draw in array order.
Later records and later batches win at equal depth.

```c
web_instances_t *groups[] = {nearby, distant};
bool submitted = web_instances_draw_many(groups, sizeof(groups) / sizeof(groups[0]), &view);
```

WebGPU uploads the view once, tests scaled mesh spheres against all six planes and
compacts visible IDs on the GPU. Each distinct batch gets its own GPU-written instance
count for `drawIndexedIndirect`. The host caches the render bundle until the batch list
changes or a member is released. Camera edits and instance updates reuse it. One queue
submission covers all groups including the final display pass. Only the diagnostic
`await device.selection(index)` reads the IDs back for a zero-based batch index in the
most recent submission. Omitting the index selects the first batch.

The raster pass uses WebGL's
bottom-up orientation to match subpixel rounding. This costs one additional full-size
colour texture and a fullscreen pass that copies rows in reverse order without filtering.
See the [browser comparison](../../tests/README.md#webgpu-instance-comparison).

## WebGPU view inside a WebGL game

Link `nn3d_web_inset` for a second opaque view inside the normal Emscripten game.
Copy `web_instances.mjs` and `web_instances.wgsl` beside the game script. The
[flight chart](../../examples/spaceship/README.md#browser-flight-chart) uses
this pass after the main scene and before HUD text.

Initialize a zeroed `web_inset_t` with `web_inset_init` and a fixed mesh and count.
Keep all CPU geometry alive until `web_inset_deinit` so a device change can rebuild the
batch. Submit a rectangle, camera and complete instance array with `web_inset_draw` each
frame. The rectangle must fit inside the single-sample canvas. Its origin is bottom left.
Draw after the regular scene with the default framebuffer bound. The pass restores that
framebuffer and its full viewport. Subsequent custom draws should bind their own state.
Release on context loss or shutdown and initialize again after restoration.

The first frame uses the current WebGL 2 instance renderer. Pass `true` to request
WebGPU asynchronously. When ready, the WebGPU backend renders the inset offscreen
and transfers the image to the game through a canvas texture upload. The browser may
copy this image. A WebGL blit places it in the game without filtering. Device loss,
adapter denial or a rejected transfer return the inset to WebGL 2. Each module can
own either one inset or one standalone instance device. The main scene, materials,
shadows and HUD still run in WebGL 2.

## Rigid parts with different colours

When adjacent opaque parts differ only in their linear tint, use the multipart
uploader to draw them as one scene node. This also combines their shadow casters.
All positions must already be in the same local space. Each group shares one pose,
material, texture, visibility bound, detail selection and set of local lights. Keep
moving parts, independently hidden objects and differing finishes separate.

Reserve the exact vertex and index totals with
`render_parts_init`. Append each source mesh in triangle order with
`render_parts_append`, releasing its CPU storage after the call. Pass a zeroed
`mesh_t` to `render_parts_drawable` and use the borrowed mesh in
`scene_set_drawable`. Set the shared material tint to white to preserve the
original colours. Other tints multiply the per-part colours. The GPU retains an
extra four floats per vertex. Texture coordinates, tangents and normals are unchanged.

Keep the `render_parts_t` owner alive through the last draw and release it with
`render_parts_deinit`, including on error. Never release the borrowed mesh
separately. For a resident instance batch use `render_parts_finish` instead.
