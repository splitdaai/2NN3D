# Lighting and materials

## Lighting a view

Keep local lights alive until `render_draw` returns. For example, to add a warm point and
a downward spot to an existing view, set `local_lights` on its `render_pass_t`.

```c
light_t lights[] = {
    {.type = LIGHT_POINT, .position = {0, 2, 0}, .color = {1, 0.7f, 0.4f},
     .intensity = 3, .range_m = 8},
    {.type = LIGHT_SPOT, .position = {2, 3, 0}, .direction = {0, -1, 0},
     .color = {1, 1, 1}, .intensity = 6, .range_m = 9, .inner_rad = 0.3f, .outer_rad = 0.6f}
};
pass.local_lights = (light_list_t){.lights = lights, .count = sizeof(lights) / sizeof(lights[0])};
```

Positions are in world metres. Use linear RGB and relative intensity at one metre. A light
falls off with inverse square distance, capped at 1 cm, and fades smoothly to zero at its
range. At the exact emitter position, the light strikes along the surface normal.
Spot angles are measured from the axis in radians. Only sunlight casts shadows.
Each individually drawn mesh receives up to `LIGHTS_PER_DRAW` nearby lights. The renderer
selects the lights closest to the mesh origin whose ranges overlap the draw queue's
bounding sphere. That sphere covers all levels of detail and includes the posed skin bounds.
Equal distances keep list order. If more lights overlap a mesh, its selection can change
abruptly as it moves. Large terrain meshes use their origin for the whole surface.
With 32 to 256 local lights, the renderer builds a world-space cluster index once per
draw, shared by the main and mirror views and lit prop cells. Three sets of 16 slice
masks reject distant emitters before the exact sphere test. These masks occupy 3 KiB
in the renderer and require no heap allocations. For shorter or longer lists, the renderer
scans every light in order and tests its range against the bounding sphere. After a successful
draw, compare `renderer.light_clusters.candidates` with
`renderer.light_clusters.queries * pass.local_lights.count` to measure the reduction
in sphere tests. Large overlapping ranges can still select the whole list.
See the [gate light example](../examples/spaceship/README.md#run-from-this-checkout).

By default, instanced batches receive sun, sky and fog only.
Consecutive meshes in one view with the same ordered selection share a single
uniform upload. A zero count skips light selection and uses a program without a
local loop for ordinary meshes.

GGX materials apply the same normal, roughness, metallic and reflectance model to sunlight,
points and spots. Tint-only materials keep diffuse lighting. Sky, ambient and emission
contribute once per surface.

### Reusing shadow maps

Fixed maps skip casters whose posed bounds miss the light cube. Fitted cascades keep
casters beyond the near plane so an object toward the light can still shadow the view.
Neither test requires the caster to appear on camera.

By default every shadow tile is redrawn. Set `pass.env.shadow.cache_revision = 1`
when the mesh buffers and cutout textures stay unchanged, as in
[Spaceship](../examples/spaceship/game.c). Change this nonzero value after editing
their contents, changing sampling state or reusing GL names, including across scenes
that share a renderer. A zero value disables reuse.

Each renderer keeps one atlas. It compares light projections and caster inputs,
including wind poses, selected meshes and alpha cutoffs. A moved caster invalidates
tiles intersecting either its previous or current bounds. Skinned casters always
refresh affected tiles because the palette can change in place. Changing the
receiver filter, bias or nonzero strength alone leaves depth intact.

## Surface and image controls

Start with [appearance_default()](../include/nn3d/appearance.h). The view borrows the
settings until `render_draw` returns. Omitting `pass.appearance` gives the same defaults.

```c
appearance_t rain = appearance_default();
rain.surface.roughness = 0.65f;
rain.lighting.sun = 0.6f;
rain.lighting.light_props = true;
rain.water.tint = (vec3_t){0.5f, 0.75f, 1};
rain.water.ripple = 0.2f;
rain.image.saturation = 0.85f;
pass.appearance = &rain;
pass.time_s = elapsed_s;
```

Set `material.water = true` on each wet surface. The tint multiplies albedo and
ripples perturb the shading normal in world XZ. Neither changes geometry or collision.
To keep a particular object's response independent of the view, set
`material.override_surface = true` and supply `material.surface`, for example
`appearance_default().surface`. Apply the material with `scene_set_material`.

`lighting.sun` scales direct sunlight on meshes and `lighting.local` scales points and
spots. `lighting.sky` scales ambient and probe light, baked light, live bounce and local
proxy reflections. Proxies receive unweighted sunlight, so setting `sun` to zero can
still leave bounced sunlight on a surface. The weights leave the background, fog,
shadow map and material emission unchanged.

With `light_props` enabled, non-grass batches use the mesh shader for maps, GGX,
shadows, water and lighting. A view with local lights selects up to `LIGHTS_PER_DRAW`
emitters per visible cell and draws each cell separately. Smaller cells can improve
selection where many ranges overlap. Grass always uses unweighted sun and ambient light
with wrapped diffuse shading. Instanced props also use unweighted sun and ambient light
when `light_props` is false.

Image contrast and saturation follow tone mapping and precede sRGB, game effects and HUD.
Try [Rover's wet course](../examples/rover/README.md) with `--wet-track`.

For [baked diffuse light, live bounce and local reflections](../src/gfx/README.md#proxy-lighting),
set `pass.indirect` to a borrowed [indirect_t](../include/nn3d/indirect.h). Each effect has an
independent strength. [Rover](../examples/rover/README.md#proxy-lighting) demonstrates them in
the starting lane.

## Time of day

Use `daylight_sample` to drive an optional sky from the game's clock. The key table stays
with the game. Hours wrap at midnight, including the interval from the last key to the
first. Colours are linear RGB. The tilt is in radians and positive tilt moves the sun
towards negative Z at midday.

```c
const daylight_cfg_t cfg = {
    .keys = keys, .count = key_count, .sunrise_hour = sunrise_hour, .tilt_rad = tilt_rad
};
daylight_t sky = {0};
if (daylight_sample(&cfg, &sky, hour) == DAYLIGHT_OK) {
    pass.daylight = &sky;
    pass.env.sky_intensity = 1;
    status = render_draw(&renderer, &pass);
    pass.daylight = NULL;
}
```

The sample is borrowed during the draw. Its zenith and ground colours light upward and
downward surfaces. Sunlight and shadow strength fade at the horizon. The same gradient
and sun glow colour the sky and the fog. Material `fog_per_m` gives the density at world
height zero. Set `falloff_per_m` to zero for constant density. A null daylight pointer
keeps the clear background or cubemap and the original ambient and fog settings.
