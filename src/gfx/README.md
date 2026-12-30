The only code that includes OpenGL, always through `gl.h`. Stay inside the calls shared by OpenGL 3.3 core and OpenGL ES 3.0 so the web build works. `glsl.c` holds the built-in shader sources without a `#version` line; `shader.c` prepends the dialect.

Games enable directional shadows through `render_env_t.shadow`. Set `center` in world coordinates.
The cube extends `radius_m` in both directions along each light-space axis. The 1024 × 1024 depth map
uses the same light direction as the material shader. A smaller radius concentrates the
available texels. Use a normalized depth bias to suppress self-shadowing and a strength
from zero (disabled) to one (no direct light in shadow). Outside the map, lighting is unchanged.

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

## Scene resolution and temporal antialiasing

Leave `render_pass_t.scene_percent` at zero for full resolution. Values from 50 to 100
scale the scene and its planar capture. `quality_scene_pixels` rounds each axis up.
Projection aspect and detail selection still use the display size. Tone mapping,
post-processing and HUD output retain their requested dimensions. Reducing scene
resolution can soften fine detail. Leave adaptive scaling off for fixed-quality comparisons.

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
and borrows one pixel of neighbouring depth along silhouettes. It has no per-object
motion vectors. Rapid motion at similar depths and translucent surfaces can leave trails.

Each renderer tracks one view and allocates two display-sized colour histories on first
use. Together these cost 16 bytes per display pixel in RGBA16F or 8 in RGBA8. A sampleable
depth texture replaces the scene depth renderbuffer. Disabling temporal rendering frees
both histories. Changing the camera node, clipping planes, scene size, display size
or target format starts fresh, as does a failed draw. Set `reset_history` for one frame
on teleports, camera cuts, scene replacement and long pauses. That frame is unjittered.

## Specular probes and baked occlusion

Pass a live skybox in `render_pass_t.reflection_probe` and set `env.reflection_strength`
to mix its radiance into GGX specular. The probe can also be the visible skybox. A missing
probe or zero strength keeps the flat or daylight specular term. Reflections sample the
cubemap along the view reflection vector, with roughness selecting a blurrier mip. This
models distant environments without rendering the scene into a probe every frame.

For packed linear RGB maps, set the material's `occlusion_strength` to apply red as baked
ambient occlusion. Green remains roughness and blue remains metallic. The red channel
only changes indirect diffuse and specular light. glTF uses this path when the occlusion
and metallic-roughness properties name the same texture and base UV set.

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

Pass a borrowed array of up to RENDER_GAME_STAGES entries in pass.stages and set
pass.stage_count. Each entry chooses a program, an input and a positive integer divisor.
RENDER_PREVIOUS samples the preceding result. RENDER_DISPLAY samples the display image
after any FXAA and before game effects. Viewport dimensions divide by the divisor,
rounding up. The optional pass.post runs last at full size and samples the preceding
result. Without it the last array entry must have divisor one. The renderer reuses
intermediate targets by size and format. It owns their GL names until replacement
or render_deinit.

Set pass.measure_stages to query elapsed GPU time for bloom, output and the game effects
together as three independent groups. This takes precedence over measure_gpu because
elapsed queries cannot nest. The fifth profiler row shows the last completed results
in milliseconds and N/A when unavailable. Leave both flags off during external queries.

## GGX materials

Start with `scene_material_default()` and assign the result with `scene_set_material`.
The default is a rough white non-metal. A tint-only initializer keeps Lambert shading.
For a custom indexed mesh, split mirrored UV seams and call `mesh_cpu_tangents` before
upload. The OBJ, glTF and terrain builders already supply tangent frames.

Use a base colour texture in `TEXTURE_SRGB` and a linear RGB tint. Set `metallic` and
`roughness` from zero to one. A packed `TEXTURE_LINEAR` map multiplies the factors by
blue and green respectively. Set both factors to one to use the packed values directly.
The shader clamps perceptual roughness to 0.089 to reduce specular aliasing. Direct light
uses GGX with height-correlated Smith visibility and Schlick Fresnel.

Without daylight, set `env.ambient` for diffuse light and `env.sky_ambient` for the flat
specular contribution. With `pass.daylight` set, both use the ground and zenith colours
blended according to the mapped normal. Adjust `env.sky_intensity` to scale both together
with the sky. Emission stays independent of light and shadow.

Supply a tangent-space normal map in `TEXTURE_LINEAR`. A flat texel is (128, 128, 255).
`normal_scale` scales the X and Y components, with zero restoring the mesh normal.
For emission, set a linear `emissive` colour and a positive `emissive_strength`. An
optional `TEXTURE_SRGB` emissive map multiplies the result, including in shadow.
The scene borrows all texture handles. Keep them live until the material is removed.

## Rigid parts with different colours

When adjacent opaque parts differ only in their linear tint, use the multipart
uploader to draw them as one scene node. This also combines their shadow casters.
All positions must already be in the same local space. Each group shares one pose,
material, texture, visibility bound, detail selection and set of local lights. Keep
moving parts, independently hidden objects and differing finishes separate.

With `NN3D_WITH_INSTANCES` enabled, reserve the exact vertex and index totals with
`render_parts_init`. Append each source mesh in triangle order with
`render_parts_append`, releasing its CPU storage after the call. Pass a zeroed
`mesh_t` to `render_parts_drawable` and use the borrowed mesh in
`scene_set_drawable`. Set the shared material tint to white to preserve the
original colours. Other tints multiply the per-part colours. The GPU retains an
extra four floats per vertex. Texture coordinates, tangents and normals are unchanged.

Keep the `render_parts_t` owner alive through the last draw and release it with
`render_parts_deinit`, including on error. Never release the borrowed mesh
separately. For a resident instance batch use `render_parts_finish` instead.
The [Copper Wash drive](../../tests/benchmark/ORBIT.md#compare-material-batching)
shows how to stage a single source part at a time.

## Optional browser instance backend

The Emscripten target `nn3d_web_instances` exposes the
[web_instances API](../../include/nn3d/web_instances.h). It renders one opaque,
white-albedo batch with directional light, ambient light and per-instance tint.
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

WebGPU tests scaled mesh spheres against all six planes, computes stable offsets and
compacts visible IDs on the GPU. The GPU writes the instance count for `drawIndexedIndirect`.
Only the diagnostic `device.selection()` reads the IDs back. The raster pass uses WebGL's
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
