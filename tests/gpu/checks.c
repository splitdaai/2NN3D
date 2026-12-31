/* Checks each renderer switch against the same bypass image at a fixed camera pose. */

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "nn3d/menu.h"

enum { GPU_SHADOW_X = 188, GPU_SHADOW_Y = 90, GPU_MIN_RED_DROP = 4 };

enum {
    GPU_DITHER_MARGIN = 2,
    GPU_FXAA_SHARE = 10,
    GPU_FXAA_MAX_ROW_WIDTH = 3
};
static const float GPU_ANISO_REQUEST = 8.0f;
static const float GPU_ANISO_INVALID = -1.0f;
static const float GPU_CHAIN_STRENGTH = 0.1f;

/* Expected samples in the half-size reference image, in pixels from its top left. */
enum {
    GPU_MENU_ROWS = 2,
    GPU_MENU_BAR_X = 56,
    GPU_MENU_TEXT_X = 64,
    GPU_MENU_PLAY_Y = 49,
    GPU_MENU_BACK_Y = 69
};

typedef struct {
    const char *name;
    unsigned effect;
} gpu_switch_t;

/* Each row enables just one effect. GPU_OFF is their common bypass. */
static const gpu_switch_t GPU_SWITCHES[] = {
    { .name = "shadows", .effect = GPU_SHADOW },
    { .name = "filtered shadows", .effect = GPU_SHADOW | GPU_FILTER },
    { .name = "cascades", .effect = GPU_SHADOW | GPU_CASCADES },
    { .name = "filtered cascades", .effect = GPU_SHADOW | GPU_CASCADES | GPU_FILTER },
    { .name = "fog", .effect = GPU_FOG },
    { .name = "post-processing", .effect = GPU_POST },
    { .name = "MSAA", .effect = GPU_MSAA },
    { .name = "FXAA", .effect = GPU_FXAA },
    { .name = "anisotropy", .effect = GPU_ANISOTROPY }
};

typedef struct {
    size_t x;
    size_t y;
    size_t width;
    size_t height;
} gpu_patch_t;

typedef struct {
    size_t changed;
    size_t beyond_dither;
    size_t partial;
} gpu_patch_counts_t;

/* Bottom-left coordinates. The crest patch straddles the terrain silhouette. */
static const gpu_patch_t GPU_SLOPE = { .x = 65, .y = 63, .width = 28, .height = 12 };
static const gpu_patch_t GPU_CREST = { .x = 52, .y = 99, .width = 42, .height = 36 };
/* The block's shadow crosses this uniformly lit patch to the right of the block. */
static const gpu_patch_t GPU_EDGE = { .x = 174, .y = 76, .width = 44, .height = 32 };
static const gpu_patch_t GPU_SKY = { .x = 16, .y = 154, .width = 50, .height = 16 };
static const gpu_patch_t GPU_BOX_EDGE = { .x = 144, .y = 86, .width = 10, .height = 22 };
/* The slope hides the bottom of the block here only with working depth tests. */
static const gpu_patch_t GPU_FRONT = { .x = 152, .y = 78, .width = 16, .height = 6 };
/* Each row crosses the same slanted ridge once, clear of the horizontal crest. */
static const gpu_patch_t GPU_DIAGONAL = { .x = 0, .y = 106, .width = 32, .height = 20 };
static const vec3_t GPU_LUMA = { 0.2126f, 0.7152f, 0.0722f };
static const hud_layout_cfg_t GPU_MENU_LAYOUT = {
    .reference_width = 160, .reference_height = 90, .user_scale = 1
};
static const hud_rect_t GPU_MENU_PANEL = {.x = 8, .y = 6, .width = 96, .height = 40};
static const float GPU_MENU_PIXEL = 2;

static const float GPU_FOV_GAIN_RAD = 0.25f;
static const float GPU_LAST_TILE_Z_M = -50;
static const float GPU_OUTSIDE_Z_M = -200;

/* Compare identical receivers before and after translating the entire view. */
static gpu_status_t gpu_check_cascades(game_t *game);

/* Check the same point under the block's shadow with the fixture's off-origin eye. */
static gpu_status_t gpu_check_ggx_receiver(game_t *game);

/* Translate the complete fixture until scene_update restores the local poses. */
static void gpu_move_fixture(scene_t *scene, int32_t offset_m);

/* Verify both atlas sampling modes relative to an unshadowed view. */
static gpu_status_t gpu_check_tiles(game_t *game);

/* Both fixture meshes intersect every slice. Report the caster-only cost. */
static bool gpu_check_caster_stats(const perf_render_t *total, const perf_render_t *visible,
                                   uint32_t count);

/* A wider chase lens must expand a fitted tile without changing its depth interval. */
static gpu_status_t gpu_check_moving_lens(game_t *game);

/* A high block casts into a fitted tile but lies outside the original fixed cube. */
static gpu_status_t gpu_check_high_caster(game_t *game);

/* Count submissions with the ridge in only the far tile or outside all tiles. */
static gpu_status_t gpu_check_culling(game_t *game, float ridge_z_m, uint64_t ridge_draws);

/* Zero strength must skip debug tint as well as every caster draw. */
static gpu_status_t gpu_check_tint(game_t *game);

/* Exercises every switch, then restores bypass at this viewport size. */
static gpu_status_t gpu_check_size(game_t *game, unsigned divisor);

/* Return the number of tightly packed pixels in this fixture viewport. */
static size_t gpu_active_pixels(uint32_t divisor);

/* Make the full-size, evenly lit view shared by multisample checks. */
static render_pass_t gpu_make_msaa_pass(const game_t *game);

/* Keep the full post chain when two samples are unavailable, then restore bypass. */
static bool gpu_check_msaa_chain(game_t *game);

/* Compare one draw with the first bypass in the borrowed game. */
static bool gpu_check_chain_frame(game_t *game, const render_pass_t *pass, size_t index);

/* Reuse both renderbuffers when different requests select the same actual coverage. */
static bool gpu_check_msaa_cache(game_t *game);

/* Draw a new request on the borrowed renderer. Equal coverage keeps the same GL names. */
static bool gpu_check_msaa_reuse(renderer_t *renderer, const render_pass_t *pass);

/* A disabled cache survives toggling at the same size but must release stale storage. */
static bool gpu_check_msaa_resize(renderer_t *renderer, render_pass_t pass);

/* Check texture handle lifetimes against the borrowed fixture's live white texture. */
static bool gpu_check_texture_handles(const game_t *game);

/* Reject a live cubemap made from six copies of the borrowed image path. */
static bool gpu_check_cube(const char *path);

/* Neither anisotropy call may disturb a different texture on the current unit. */
static bool gpu_check_binding(texture_t bound, texture_t target);

/* Reject filter changes on a borrowed name once the owning texture is released. */
static bool gpu_check_released(texture_t borrowed, texture_t bound);

/* Checks every submission counter from the bypass capture, including disabled GPU timing. */
static bool gpu_check_bypass_stats(const perf_render_t *stats, bool resize);

/* Draw an anchored panel for the required renderer. Report layout or readback failures. */
static gpu_status_t gpu_check_menu(game_t *game, unsigned divisor);

/* Pack two rows into the required scene scratch space. Fail on a layout or menu error. */
static gpu_status_t gpu_build_menu(game_t *game, menu_layers_t *layers, menu_layout_t rows);

/* Check the focus shape plus the text colours in the required panel capture. */
static gpu_status_t gpu_check_rows(const game_t *game, unsigned divisor, hud_view_t view);

/* Reports the actual and expected values of one named bypass metric. */
static bool gpu_expect_count(const char *label, uint64_t actual, uint64_t expected);

/* Checks one independent enabled capture against the previously captured bypass. */
static gpu_status_t gpu_check_switch(game_t *game, gpu_switch_t feature, unsigned divisor);

/* Capture an effect in the game fixture. Restore the texture parameter even on failure. */
static gpu_status_t gpu_capture_switch(game_t *game, uint32_t effect, uint32_t divisor);

/* Check the switch's visual contract against the borrowed fixture's last capture. */
static bool gpu_check_feature(const game_t *game, uint32_t effect, uint32_t divisor,
                              size_t changed);

/* Reject changes to a featureless patch or most of the display. */
static bool gpu_check_fxaa(const game_t *game, uint32_t divisor, size_t changed);

/* Count intermediate edge shades in one row of the fixture. */
static bool gpu_count_edge_row(const game_t *game, gpu_patch_counts_t *counts, size_t row,
                                uint32_t divisor);

/* Check actual coverage against the device limit before checking the silhouette. */
static bool gpu_check_msaa(const game_t *game, uint32_t divisor);

/* Compare the block's left silhouette with the two solid colours on either side. */
static bool gpu_check_silhouette(const game_t *game, uint32_t divisor);

/* Set, clamp and read back anisotropy on the fixture's mipmapped white texture. */
static bool gpu_check_anisotropy(texture_t texture);

/* Verify that restoring the bypass undoes every change in the active viewport. */
static gpu_status_t gpu_check_restore(game_t *game, gpu_switch_t feature, uint32_t divisor);

/* Checks that a named metric meets its condition. Logs the measured count on every platform. */
static bool gpu_report(const char *label, bool passed, size_t count);

/* Counts unequal RGBA pixels over the active part of the frame. */
static size_t gpu_changed(const gpu_frame_t *before, const gpu_frame_t *after, size_t count);

/* Measures one projected patch relative to the fully shadowed sample. */
static gpu_patch_counts_t gpu_measure_patch(const game_t *game, gpu_patch_t patch,
                                            unsigned divisor, size_t sample);

/* True for a matching receiver whose red channel lies strictly between lit and dark. */
static bool gpu_is_partial_shadow(const game_t *game, size_t idx, size_t sample);

/* Checks open receivers and the interior and edge of the block's cast shadow. */
static bool gpu_check_shadow(const game_t *game, unsigned divisor, bool filtered);

/* Counts pixels that got brighter under a shadow. Only direct light may be removed. */
static size_t gpu_brighter_pixels(const game_t *game, size_t count);

/* Counts pixels whose neutral output disagrees with Rec. 709 luminance. */
static size_t gpu_gray_errors(const game_t *game, size_t count);

/* Reports the contents of the bypass image to reject a clear-only render. */
static bool gpu_has_geometry(const gpu_frame_t *frame, size_t count);

/* True when the borrowed RGB pixels differ by at most one dithered code per channel. */
static bool gpu_is_same_color(const uint8_t *pixel, const uint8_t *reference);

/* Check the local light fixture and distant-light bypass in each shadow and material mode. */
static gpu_status_t gpu_check_local_lighting(game_t *game);

/* Compare both mesh programs on the borrowed fogged fixture with the selected shadow mode. */
static gpu_status_t gpu_check_remote_light(game_t *game, unsigned mode);

float gpu_measure_luma(const uint8_t pixel[GPU_RGBA])
{
    assert(pixel != NULL);
    return vec_dot(GPU_LUMA, vec_make(pixel[0], pixel[1], pixel[2]));
}

gpu_status_t gpu_check_switches(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    static gpu_status_t (*const checks[])(game_t *) = {
        gpu_check_morph,
        gpu_check_bar, gpu_check_bloom, gpu_check_material, gpu_check_mapped,
        gpu_check_texture_memory, gpu_check_output, gpu_check_day, gpu_check_local_lighting,
        gpu_check_appearance, gpu_check_grain, gpu_check_indirect
    };
    for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); ++i) {
        gpu_status_t status = checks[i](game);
        if (status != GPU_OK)
            return status;
    }
    bool chain = gpu_check_msaa_chain(game);
    if (!chain)
        return GPU_ERR_PICTURE;
    bool cached = gpu_check_msaa_cache(game);
    bool handles = gpu_check_texture_handles(game);
    if (!cached || !handles)
        return GPU_ERR_PICTURE;
    /* The second size forces reallocation of the post framebuffer. */
    gpu_status_t full = gpu_check_size(game, 1);
    gpu_status_t half = gpu_check_size(game, GPU_HALF_SIZE_DIVISOR);
    if (full != GPU_OK || half != GPU_OK)
        return full != GPU_OK ? full : half;
    return gpu_check_cascades(game);
}

static gpu_status_t gpu_check_local_lighting(game_t *game)
{
    assert(game != NULL);
    gpu_status_t lights = gpu_check_lights(game);
    if (lights != GPU_OK)
        return lights;
    const unsigned tint = GPU_CASCADES | GPU_FILTER | GPU_CASCADE_TINT;
    const unsigned modes[] = {GPU_OFF, tint, GPU_GGX_GROUND, tint | GPU_GGX_GROUND};
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        gpu_status_t remote = gpu_check_remote_light(game, modes[i]);
        if (remote != GPU_OK)
            return remote;
    }
    return GPU_OK;
}

static gpu_status_t gpu_check_remote_light(game_t *game, unsigned mode)
{
    assert(game != NULL);
    unsigned effects = GPU_SHADOW | GPU_FOG | mode;
    gpu_status_t status = gpu_capture(game, &game->baseline, effects, 1);
    if (status != GPU_OK)
        return status;
    status = gpu_capture(game, &game->candidate, effects | GPU_REMOTE_LIGHT, 1);
    if (status != GPU_OK)
        return status;
    for (size_t i = 0; i < GPU_PIXELS; i++) {
        if (!gpu_is_same_color(game->candidate.pixels[i], game->baseline.pixels[i]))
            return GPU_ERR_PICTURE;
    }
    printf("PASS %s %s shadows and fog within one code with a distant light\n",
           (mode & GPU_GGX_GROUND) ? "GGX" : "Lambert",
           (mode & GPU_CASCADES) ? "tinted cascaded" : "fixed");
    return GPU_OK;
}

static gpu_status_t gpu_check_size(game_t *game, unsigned divisor)
{
    assert(game != NULL && divisor > 0);
    printf("Viewport %u x %u\n", GPU_WIDTH / divisor, GPU_HEIGHT / divisor);
    const render_target_t *target = &game->renderer.scene_target;
    bool resize = target->width_px != GPU_WIDTH / (int32_t)divisor ||
                  target->height_px != GPU_HEIGHT / (int32_t)divisor ||
                  target->floating != game->renderer.float_supported;
    gpu_status_t status = gpu_capture(game, &game->baseline, GPU_OFF, divisor);
    if (status != GPU_OK)
        return status;
    bool counters = gpu_check_bypass_stats(&game->renderer.stats, resize);
    size_t pixels = gpu_active_pixels(divisor);
    bool geometry = gpu_has_geometry(&game->baseline, pixels);
    gpu_status_t verdict = counters && geometry ? GPU_OK : GPU_ERR_PICTURE;
    for (size_t i = 0; i < sizeof(GPU_SWITCHES) / sizeof(GPU_SWITCHES[0]); i++) {
        status = gpu_check_switch(game, GPU_SWITCHES[i], divisor);
        if (status != GPU_OK) {
            fprintf(stderr, "FAIL %s at divisor %u (status %d)\n",
                    GPU_SWITCHES[i].name, divisor, status);
            verdict = status;
        }
    }
    status = gpu_check_menu(game, divisor);
    return verdict == GPU_OK ? status : verdict;
}

static gpu_status_t gpu_check_menu(game_t *game, unsigned divisor)
{
    assert(game != NULL);
    assert(divisor == 1 || divisor == GPU_HALF_SIZE_DIVISOR);
    hud_view_t view = {.width_px = GPU_WIDTH / (int32_t)divisor,
                       .height_px = GPU_HEIGHT / (int32_t)divisor, .scale = 1};
    hud_layout_t layout = {0};
    hud_status_t status = hud_layout_init(&layout, view, GPU_MENU_LAYOUT);
    if (status != HUD_OK)
        return GPU_ERR_RUN;
    hud_rect_t panel = {0};
    status = hud_anchor(&panel, &layout, HUD_BOTTOM_RIGHT, GPU_MENU_PANEL);
    if (status != HUD_OK)
        return GPU_ERR_RUN;
    menu_layout_t rows = {.bounds = panel, .pixel_size = hud_pixel_size(&layout, GPU_MENU_PIXEL)};
    menu_layers_t layers = {0};
    gpu_status_t menu = gpu_build_menu(game, &layers, rows);
    if (menu != GPU_OK)
        return menu;
    renderer_t *renderer = &game->renderer;
    render_status_t draw = render_draw_hud_rect(renderer, view, panel, vec_zero());
    if (draw == RENDER_OK)
        draw = render_draw_hud_batch(renderer, view, &layers.normal, vec_make(1, 1, 1));
    if (draw == RENDER_OK)
        draw = render_draw_hud_batch(renderer, view, &layers.focused, vec_make(0, 1, 1));
    if (draw == RENDER_OK)
        draw = render_read_rgba((uint8_t *)game->candidate.pixels, view.width_px, view.height_px);
    if (draw != RENDER_OK)
        return GPU_ERR_RENDER;
    return gpu_check_rows(game, divisor, view);
}

static gpu_status_t gpu_build_menu(game_t *game, menu_layers_t *layers, menu_layout_t rows)
{
    assert(game != NULL);
    assert(layers != NULL);
    const char *words[] = {"Play", "Back"};
    menu_item_t items[] = {{.kind = MENU_ACTION}, {.kind = MENU_ACTION, .label = 1}};
    menu_page_t page = {.items = items, .count = GPU_MENU_ROWS};
    menu_cfg_t cfg = {.strings = words, .string_count = GPU_MENU_ROWS, .delay_s = 1, .repeat_s = 1};
    menu_t menu = {0};
    menu_status_t status = menu_init(&menu, cfg, &page);
    if (status != MENU_OK)
        return GPU_ERR_RUN;
    size_t half = GPU_OVERLAY_VERTICES / GPU_MENU_ROWS;
    *layers = (menu_layers_t){
        .normal = {.vertices = game->overlay_vertices, .capacity = half},
        .focused = {.vertices = game->overlay_vertices + half, .capacity = half}
    };
    status = menu_draw(&menu, layers, rows);
    return status == MENU_OK ? GPU_OK : GPU_ERR_RUN;
}

static gpu_status_t gpu_check_rows(const game_t *game, unsigned divisor, hud_view_t view)
{
    assert(game && (divisor == 1 || divisor == GPU_HALF_SIZE_DIVISOR));
    /* The upper P and lower B have lit upper-left cells. Only the upper row has a bar. */
    size_t scale = GPU_HALF_SIZE_DIVISOR / divisor;
    size_t width = (size_t)view.width_px;
    size_t height = (size_t)view.height_px;
    size_t upper = (height - 1 - GPU_MENU_PLAY_Y * scale) * width;
    size_t lower = (height - 1 - GPU_MENU_BACK_Y * scale) * width;
    size_t bar = GPU_MENU_BAR_X * scale;
    size_t text = GPU_MENU_TEXT_X * scale;
    const uint8_t active[] = {0, 255, 255};
    const uint8_t idle[] = {255, 255, 255};
    const uint8_t black[] = {0, 0, 0};
    bool ok = memcmp(game->candidate.pixels[upper + bar], active, GPU_RGB) == 0 &&
              memcmp(game->candidate.pixels[lower + bar], black, GPU_RGB) == 0 &&
              memcmp(game->candidate.pixels[upper + text], active, GPU_RGB) == 0 &&
              memcmp(game->candidate.pixels[lower + text], idle, GPU_RGB) == 0;
    printf("%s anchored menu at %zu x %zu\n", ok ? "PASS" : "FAIL", width, height);
    return ok ? GPU_OK : GPU_ERR_PICTURE;
}

static size_t gpu_active_pixels(uint32_t divisor)
{
    assert(divisor == 1 || divisor == GPU_HALF_SIZE_DIVISOR);
    return GPU_PIXELS / (divisor * divisor);
}

static render_pass_t gpu_make_msaa_pass(const game_t *game)
{
    assert(game != NULL);
    return (render_pass_t){
        .scene = &game->scene, .camera = &game->camera,
        .env = {.light_dir = {.z = -1}, .ambient = 1, .exposure = 1},
        .width_px = GPU_WIDTH, .height_px = GPU_HEIGHT
    };
}

static bool gpu_check_msaa_chain(game_t *game)
{
    assert(game != NULL);
    render_pass_t pass = gpu_make_msaa_pass(game);
    pass.env.bloom_strength = GPU_CHAIN_STRENGTH;
    pass.fxaa = true;
    pass.post = &game->post;
    const uint8_t requests[] = {0, RENDER_MSAA_2X, RENDER_MSAA_2X, 0};
    for (size_t i = 0; i < sizeof(requests) / sizeof(requests[0]); i++) {
        pass.samples = requests[i];
        bool valid = gpu_check_chain_frame(game, &pass, i);
        if (!valid)
            return gpu_report("MSAA post chain, failed frame", false, i);
    }
    return gpu_report("MSAA post chain, final samples", true, (size_t)game->renderer.scene_samples);
}

static bool gpu_check_chain_frame(game_t *game, const render_pass_t *pass, size_t index)
{
    assert(game != NULL && pass != NULL);
    gpu_frame_t *frame = index == 0 ? &game->baseline : &game->candidate;
    gpu_status_t status = gpu_read_pass(&game->renderer, frame, pass);
    if (status != GPU_OK || index == 0)
        return status == GPU_OK;
    bool same = memcmp(frame, &game->baseline, sizeof(*frame)) == 0;
    return same == (game->renderer.scene_samples == 0) && (pass->samples || same);
}

static bool gpu_check_msaa_cache(game_t *game)
{
    assert(game != NULL);
    renderer_t *renderer = &game->renderer;
    render_pass_t pass = gpu_make_msaa_pass(game);
    const uint8_t requests[] = {
        RENDER_MSAA_2X, RENDER_MSAA_2X, RENDER_MSAA_4X, RENDER_MSAA_4X, RENDER_MSAA_2X, 0
    };
    for (size_t i = 0; i < sizeof(requests) / sizeof(requests[0]); i++) {
        pass.samples = requests[i];
        bool reused = gpu_check_msaa_reuse(renderer, &pass);
        if (!reused)
            return gpu_report("MSAA changed equivalent attachments at request", false, i);
    }
    return gpu_check_msaa_resize(renderer, pass);
}

static bool gpu_check_msaa_reuse(renderer_t *renderer, const render_pass_t *pass)
{
    assert(renderer && pass);
    render_msaa_t prior = renderer->msaa;
    render_status_t result = render_draw(renderer, pass);
    bool clean = render_device_is_ok();
    if (result != RENDER_OK || !clean)
        return false;
    const render_msaa_t *current = &renderer->msaa;
    if (pass->samples && prior.actual != current->actual)
        return gpu_count_msaa_objects(prior) == 0;
    return current->framebuffer == prior.framebuffer && current->color == prior.color &&
           current->depth == prior.depth;
}

static bool gpu_check_msaa_resize(renderer_t *renderer, render_pass_t pass)
{
    assert(renderer && !pass.samples && !renderer->scene_samples);
    render_msaa_t prior = renderer->msaa;
    size_t expected = renderer->target_objects;
    if (prior.framebuffer) {
        if (expected < RENDER_MSAA_OBJECTS || gpu_count_msaa_objects(prior) != RENDER_MSAA_OBJECTS)
            return false;
        expected -= RENDER_MSAA_OBJECTS;
    }
    /* Keeping width fixed catches a cache that compares only the first dimension. */
    pass.height_px /= GPU_HALF_SIZE_DIVISOR;
    render_status_t result = render_draw(renderer, &pass);
    size_t live = gpu_count_msaa_objects(prior);
    bool clean = render_device_is_ok();
    bool released = live == 0 && !renderer->msaa.framebuffer &&
                    renderer->target_objects == expected;
    return gpu_report("MSAA reuse and release on resize, live targets",
                      result == RENDER_OK && clean && released, renderer->target_objects);
}

static bool gpu_check_texture_handles(const game_t *game)
{
    assert(game != NULL);
    char path[PATH_BYTES] = {0};
    gpu_status_t found = gpu_asset_path(path, sizeof(path), GPU_WHITE_IMAGE);
    if (found != GPU_OK)
        return false;
    bool cube = gpu_check_cube(path);
    texture_t owned = texture_empty();
    texture_status_t loaded = texture_load_2d(&owned, path, TEXTURE_SRGB);
    if (loaded != TEXTURE_OK)
        return false;
    bool binding = gpu_check_binding(game->white, owned);
    texture_t borrowed = owned;
    texture_deinit(&owned);
    bool released = gpu_check_released(borrowed, game->white);
    return cube && binding && released;
}

static bool gpu_check_cube(const char *path)
{
    assert(path != NULL);
    const char *faces[TEXTURE_CUBE_FACES] = {0};
    for (size_t i = 0; i < TEXTURE_CUBE_FACES; i++)
        faces[i] = path;
    texture_t cube = texture_empty();
    texture_status_t loaded = texture_load_cube(&cube, faces, TEXTURE_SRGB);
    if (loaded != TEXTURE_OK)
        return false;
    texture_status_t status = texture_set_anisotropy(cube, GPU_ANISO_REQUEST);
    float actual = texture_anisotropy(cube);
    texture_deinit(&cube);
    bool clean = render_device_is_ok();
    bool rejected = status == TEXTURE_ERR_ARG && actual == 0 && clean;
    return gpu_report("anisotropy rejects cubemap", rejected, (size_t)rejected);
}

static bool gpu_check_binding(texture_t bound, texture_t target)
{
    assert(bound.id && target.id && bound.id != target.id);
    texture_bind(bound, 0);
    texture_status_t status = texture_set_anisotropy(target, GPU_ANISO_REQUEST);
    bool write = texture_is_bound_2d(bound);
    float actual = texture_anisotropy(target);
    bool read = texture_is_bound_2d(bound);
    bool clean = render_device_is_ok();
    bool valid = status == TEXTURE_OK && actual >= 1 && clean && write && read;
    return gpu_report("anisotropy binding preserved after set/get", valid, (size_t)write + read);
}

static bool gpu_check_released(texture_t borrowed, texture_t bound)
{
    assert(borrowed.id && bound.id && borrowed.id != bound.id);
    texture_bind(bound, 0);
    texture_status_t status = texture_set_anisotropy(borrowed, GPU_ANISO_REQUEST);
    float value = texture_anisotropy(borrowed);
    float actual = texture_anisotropy(bound);
    bool clean = render_device_is_ok();
    bool passed = status == TEXTURE_ERR_ARG && value == 0 && actual == 1 && clean;
    printf("%s released anisotropy handle, status %d, read %.1f, bound texture %.1f\n",
           passed ? "PASS" : "FAIL", (int)status, value, actual);
    return passed;
}

static bool gpu_check_bypass_stats(const perf_render_t *stats, bool resize)
{
    assert(stats != NULL);
    bool draws = gpu_expect_count("draw calls", stats->draw_calls, 3);
    bool triangles = gpu_expect_count("triangles", stats->triangles, 25);
    bool programs = gpu_expect_count("program binds", stats->program_binds, 2);
    bool textures = gpu_expect_count("texture binds", stats->texture_binds, resize ? 6u : 5u);
    bool timing = gpu_expect_count("GPU timing available", stats->gpu_available, 0);
    return draws && triangles && programs && textures && timing;
}

static bool gpu_expect_count(const char *label, uint64_t actual, uint64_t expected)
{
    assert(label != NULL);
    bool passed = actual == expected;
    printf("%s all off, %s (got %" PRIu64 ", expected %" PRIu64 ")\n",
           passed ? "PASS" : "FAIL", label, actual, expected);
    return passed;
}

static gpu_status_t gpu_check_switch(game_t *game, gpu_switch_t feature, unsigned divisor)
{
    assert(game != NULL && divisor > 0);
    gpu_status_t status = gpu_capture_switch(game, feature.effect, divisor);
    if (status != GPU_OK)
        return status;
    size_t changed = gpu_changed(&game->baseline, &game->candidate, gpu_active_pixels(divisor));
    /* The white texture is constant. Filtering it must not change the image. */
    bool same = feature.effect == GPU_ANISOTROPY ||
                (feature.effect == GPU_MSAA && !game->renderer.scene_samples);
    bool difference = gpu_report(feature.name, same ? changed == 0 : changed > 0, changed);
    bool passed = gpu_check_feature(game, feature.effect, divisor, changed);
    gpu_status_t bypass = gpu_check_restore(game, feature, divisor);
    if (bypass != GPU_OK)
        return bypass;
    return passed && difference ? GPU_OK : GPU_ERR_PICTURE;
}

static gpu_status_t gpu_capture_switch(game_t *game, uint32_t effect, uint32_t divisor)
{
    assert(game != NULL && divisor > 0);
    bool configured = true;
    if (effect == GPU_ANISOTROPY)
        configured = gpu_check_anisotropy(game->white);
    gpu_status_t status = gpu_capture(game, &game->candidate, effect, divisor);
    if (effect == GPU_ANISOTROPY) {
        texture_status_t reset = texture_set_anisotropy(game->white, 0);
        if (reset != TEXTURE_OK || texture_anisotropy(game->white) != 1)
            return GPU_ERR_RENDER;
    }
    if (status != GPU_OK)
        return status;
    return configured ? GPU_OK : GPU_ERR_PICTURE;
}

static bool gpu_check_feature(const game_t *game, uint32_t effect, uint32_t divisor,
                              size_t changed)
{
    assert(game != NULL && divisor > 0);
    if (effect == GPU_MSAA)
        return gpu_check_msaa(game, divisor);
    if (effect == GPU_FXAA)
        return gpu_check_fxaa(game, divisor, changed);
    if (effect & GPU_SHADOW)
        return gpu_check_shadow(game, divisor, (effect & GPU_FILTER) != 0);
    if (effect == GPU_POST) {
        size_t errors = gpu_gray_errors(game, gpu_active_pixels(divisor));
        return gpu_report("grayscale mismatches", errors == 0, errors);
    }
    return true;
}

static gpu_status_t gpu_check_restore(game_t *game, gpu_switch_t feature, uint32_t divisor)
{
    assert(game != NULL && divisor > 0);
    size_t pixels = gpu_active_pixels(divisor);
    /* Preserve filter and cascade settings when checking the zero-strength bypass. */
    uint32_t bypass = feature.effect & (GPU_FILTER | GPU_CASCADES);
    gpu_status_t status = gpu_capture(game, &game->candidate, bypass, divisor);
    if (status != GPU_OK)
        return status;
    if (feature.effect & GPU_FILTER) {
        bool counters = gpu_check_bypass_stats(&game->renderer.stats, false);
        if (!counters)
            return GPU_ERR_PICTURE;
    }
    size_t residual = gpu_changed(&game->baseline, &game->candidate, pixels);
    bool restored = gpu_report("repeat after bypass", residual == 0, residual);
    bool clean = render_device_is_ok();
    if (game->renderer.scene_samples || !clean)
        return GPU_ERR_RENDER;
    return restored ? GPU_OK : GPU_ERR_PICTURE;
}

static bool gpu_check_fxaa(const game_t *game, uint32_t divisor, size_t changed)
{
    assert(game && divisor > 0);
    size_t pixels = gpu_active_pixels(divisor);
    size_t flat = gpu_measure_patch(game, GPU_SKY, divisor, 0).changed;
    bool edges = gpu_report("FXAA changes below 10%", changed < pixels / GPU_FXAA_SHARE, changed);
    bool sky = gpu_report("FXAA flat sky changes", flat == 0, flat);
    /* A mirrored tangent smears this single diagonal over four or more pixels per row.
     * Check average width without requiring a particular MSAA pattern or support. */
    size_t spread = gpu_measure_patch(game, GPU_DIAGONAL, divisor, 0).beyond_dither;
    size_t rows = GPU_DIAGONAL.height / divisor;
    bool narrow = spread >= rows && spread <= rows * GPU_FXAA_MAX_ROW_WIDTH;
    bool diagonal = gpu_report("FXAA diagonal pixels beyond dither", narrow, spread);
    return edges && sky && diagonal;
}

static bool gpu_check_msaa(const game_t *game, uint32_t divisor)
{
    assert(game && divisor > 0);
    int32_t samples = game->renderer.scene_samples;
    int32_t limit = game->renderer.max_samples;
    bool clean = render_device_is_ok();
    printf("MSAA request 4, GL_SAMPLES %d, GL_MAX_SAMPLES %d, GL error %s\n",
           (int)samples, (int)limit, clean ? "none" : "present");
    if (!clean || samples > limit)
        return false;
    if (limit < RENDER_MSAA_2X)
        return samples == 0;
    if (!samples) {
        printf("SKIP MSAA silhouette, no compatible sample count for scene format\n");
        return game->renderer.scene_target.floating;
    }
    if (limit >= RENDER_MSAA_4X && samples != RENDER_MSAA_4X &&
        !game->renderer.scene_target.floating)
        return false;
    size_t sky = gpu_measure_patch(game, GPU_SKY, divisor, 0).beyond_dither;
    size_t ground = gpu_measure_patch(game, GPU_FRONT, divisor, 0).beyond_dither;
    bool flat = gpu_report("MSAA sky pixels beyond dither", sky == 0, sky);
    bool slope = gpu_report("MSAA ground pixels beyond dither", ground == 0, ground);
    return gpu_check_silhouette(game, divisor) && flat && slope;
}

static bool gpu_check_silhouette(const game_t *game, uint32_t divisor)
{
    assert(game != NULL && divisor > 0);
    gpu_patch_counts_t counts = {0};
    size_t bottom = GPU_BOX_EDGE.y / divisor;
    size_t top = (GPU_BOX_EDGE.y + GPU_BOX_EDGE.height) / divisor;
    for (size_t y = bottom; y < top; y++) {
        size_t row = y * (GPU_WIDTH / divisor);
        bool valid = gpu_count_edge_row(game, &counts, row, divisor);
        if (!valid)
            return false;
    }
    bool hard = gpu_report("intermediate box pixels off", counts.changed == 0, counts.changed);
    bool mixed = gpu_report("intermediate box pixels on", counts.partial > 0, counts.partial);
    return hard && mixed;
}

static bool gpu_count_edge_row(const game_t *game, gpu_patch_counts_t *counts, size_t row,
                                uint32_t divisor)
{
    assert(game != NULL && counts != NULL && divisor > 0);
    size_t left = row + GPU_BOX_EDGE.x / divisor;
    size_t right = row + (GPU_BOX_EDGE.x + GPU_BOX_EDGE.width) / divisor;
    assert(right < GPU_PIXELS);
    /* The ground is green, the block red. Leave room for display dither. */
    int32_t high = game->baseline.pixels[left][1] - GPU_DITHER_MARGIN;
    int32_t low = game->baseline.pixels[right][1] + GPU_DITHER_MARGIN;
    if (high <= low)
        return false;
    for (size_t i = left; i < right; i++) {
        int32_t off = game->baseline.pixels[i][1];
        int32_t on = game->candidate.pixels[i][1];
        counts->changed += off > low && off < high;
        counts->partial += on > low && on < high;
    }
    return true;
}

static bool gpu_check_anisotropy(texture_t texture)
{
    assert(texture_is_live(texture));
    float limit = texture_anisotropy_limit();
    if (texture_anisotropy(texture) != 1)
        return false;
    texture_status_t negative = texture_set_anisotropy(texture, GPU_ANISO_INVALID);
    texture_status_t invalid = texture_set_anisotropy(texture, NAN);
    texture_status_t empty = texture_set_anisotropy(texture_empty(), 1);
    if (negative != TEXTURE_ERR_ARG || invalid != TEXTURE_ERR_ARG || empty != TEXTURE_ERR_ARG)
        return false;
    texture_status_t clamped = texture_set_anisotropy(texture, limit + 1);
    if (clamped != TEXTURE_OK || texture_anisotropy(texture) != limit)
        return false;
    texture_status_t status = texture_set_anisotropy(texture, GPU_ANISO_REQUEST);
    if (status != TEXTURE_OK)
        return false;
    float actual = texture_anisotropy(texture);
    printf("anisotropy request %.1f, limit %.1f, readback %.1f%s\n",
           GPU_ANISO_REQUEST, limit, actual, limit == 1 ? " (extension unavailable)" : "");
    bool clean = render_device_is_ok();
    return clean && actual == fminf(GPU_ANISO_REQUEST, limit);
}

static bool gpu_report(const char *label, bool passed, size_t count)
{
    printf("%s %s (%zu)\n", passed ? "PASS" : "FAIL", label, count);
    return passed;
}

static size_t gpu_changed(const gpu_frame_t *before, const gpu_frame_t *after, size_t count)
{
    assert(before != NULL && after != NULL && count <= GPU_PIXELS);
    size_t changed = 0;
    for (size_t i = 0; i < count; i++) {
        if (memcmp(before->pixels[i], after->pixels[i], GPU_RGBA) != 0)
            changed++;
    }
    return changed;
}

static gpu_patch_counts_t gpu_measure_patch(const game_t *game, gpu_patch_t patch,
                                            unsigned divisor, size_t sample)
{
    assert(game != NULL && divisor > 0);
    assert(patch.x + patch.width <= GPU_WIDTH && patch.y + patch.height <= GPU_HEIGHT);
    gpu_patch_counts_t counts = {0};
    size_t right = (patch.x + patch.width) / divisor;
    size_t top = (patch.y + patch.height) / divisor;
    for (size_t y = patch.y / divisor; y < top; y++) {
        for (size_t x = patch.x / divisor; x < right; x++) {
            size_t idx = y * (GPU_WIDTH / divisor) + x;
            const uint8_t *before = game->baseline.pixels[idx];
            const uint8_t *after = game->candidate.pixels[idx];
            counts.changed += (size_t)(memcmp(before, after, GPU_RGBA) != 0);
            counts.beyond_dither += (size_t)!gpu_is_same_color(before, after);
            counts.partial += (size_t)gpu_is_partial_shadow(game, idx, sample);
        }
    }
    return counts;
}

static bool gpu_is_partial_shadow(const game_t *game, size_t idx, size_t sample)
{
    assert(game != NULL && sample < GPU_PIXELS && idx < GPU_PIXELS);
    /* Dither can move a uniform receiver by one code between sample positions.
     * Measure the actual shadow drop against this pixel's own unshadowed value. */
    const uint8_t *reference = game->baseline.pixels[sample];
    const uint8_t *receiver = game->baseline.pixels[idx];
    int32_t lit = receiver[0];
    int32_t dark = game->candidate.pixels[sample][0];
    int32_t red = game->candidate.pixels[idx][0];
    return gpu_is_same_color(receiver, reference) && red > dark + 1 && red < lit - 1;
}

static bool gpu_check_shadow(const game_t *game, unsigned divisor, bool filtered)
{
    assert(game != NULL && divisor > 0);
    size_t sample = (GPU_SHADOW_Y / divisor) * (GPU_WIDTH / divisor) + GPU_SHADOW_X / divisor;
    size_t slope = gpu_measure_patch(game, GPU_SLOPE, divisor, sample).changed;
    size_t crest = gpu_measure_patch(game, GPU_CREST, divisor, sample).changed;
    size_t partial = gpu_measure_patch(game, GPU_EDGE, divisor, sample).partial;
    bool open = gpu_report("open slope changes", slope == 0, slope);
    bool edge = gpu_report("crest changes", crest == 0, crest);
    int32_t drop = game->baseline.pixels[sample][0] - game->candidate.pixels[sample][0];
    bool shade = gpu_report("cast shadow red drop", drop >= GPU_MIN_RED_DROP,
                            drop > 0 ? (size_t)drop : 0);
    bool softened = gpu_report("partial shadow pixels", (partial > 0) == filtered, partial);
    size_t brighter = gpu_brighter_pixels(game, gpu_active_pixels(divisor));
    bool darkened = gpu_report("pixels brightened by shadows", brighter == 0, brighter);
    return open && edge && shade && softened && darkened;
}

static size_t gpu_brighter_pixels(const game_t *game, size_t count)
{
    assert(game != NULL && count <= GPU_PIXELS);
    size_t brighter = 0;
    for (size_t i = 0; i < count; i++) {
        const uint8_t *before = game->baseline.pixels[i];
        const uint8_t *after = game->candidate.pixels[i];
        if (after[0] > before[0] || after[1] > before[1] || after[2] > before[2])
            brighter++;
    }
    return brighter;
}

static size_t gpu_gray_errors(const game_t *game, size_t count)
{
    assert(game != NULL && count <= GPU_PIXELS);
    size_t errors = 0;
    for (size_t i = 0; i < count; i++) {
        const uint8_t *rgb = game->baseline.pixels[i];
        const uint8_t *gray = game->candidate.pixels[i];
        float expected = gpu_measure_luma(rgb);
        if (gray[0] != gray[1] || gray[0] != gray[2] || fabsf(gray[0] - expected) > 2)
            errors++;
    }
    return errors;
}

static bool gpu_has_geometry(const gpu_frame_t *frame, size_t count)
{
    assert(frame != NULL && count > 0 && count <= GPU_PIXELS);
    const uint8_t *sky = frame->pixels[count - 1];
    size_t foreground = 0;
    for (size_t i = 0; i < count; i++) {
        if (!gpu_is_same_color(frame->pixels[i], sky))
            foreground++;
    }
    return gpu_report("all off, foreground pixels", foreground > 0, foreground);
}

static bool gpu_is_same_color(const uint8_t *pixel, const uint8_t *reference)
{
    assert(pixel != NULL && reference != NULL);
    for (size_t channel = 0; channel < GPU_RGB; channel++) {
        if (abs(pixel[channel] - reference[channel]) > 1)
            return false;
    }
    return true;
}

static gpu_status_t gpu_check_tiles(game_t *game)
{
    assert(game != NULL);
    const uint32_t modes[] = {GPU_SHADOW, GPU_SHADOW | GPU_FILTER};
    gpu_status_t status = gpu_capture(game, &game->baseline, GPU_OFF, 1);
    if (status != GPU_OK)
        return status;
    perf_render_t visible = game->renderer.stats;
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        status = gpu_capture(game, &game->candidate, GPU_CASCADES | modes[i], 1);
        if (status != GPU_OK)
            return status;
        bool filtered = (modes[i] & GPU_FILTER) != 0;
        bool counts = gpu_check_caster_stats(&game->renderer.stats, &visible, game->cascade_count);
        bool receivers = gpu_check_shadow(game, 1, filtered);
        if (!counts || !receivers)
            return GPU_ERR_PICTURE;
    }
    return gpu_check_tint(game);
}

static bool gpu_check_caster_stats(const perf_render_t *total, const perf_render_t *visible,
                                   uint32_t count)
{
    assert(total != NULL && visible != NULL);
    assert(count >= SHADOW_MIN_CASCADES && count <= SHADOW_MAX_CASCADES);
    if (total->draw_calls < visible->draw_calls || total->triangles < visible->triangles)
        return false;
    uint64_t draws = total->draw_calls - visible->draw_calls;
    uint64_t triangles = total->triangles - visible->triangles;
    printf("%" PRIu32 " cascade tiles, %" PRIu64 " caster draws, %" PRIu64 " triangles\n",
           count, draws, triangles);
    if (visible->draw_calls < GPU_OUTPUT_DRAWS || visible->triangles < GPU_OUTPUT_TRIANGLES)
        return false;
    return draws == count * (visible->draw_calls - GPU_OUTPUT_DRAWS) &&
           triangles == count * (visible->triangles - GPU_OUTPUT_TRIANGLES);
}

static gpu_status_t gpu_check_tint(game_t *game)
{
    assert(game != NULL);
    /* Keep all options set. Zero strength disables both tint and caster draws. */
    uint32_t bypass = GPU_CASCADES | GPU_CASCADE_TINT | GPU_FILTER;
    gpu_status_t status = gpu_capture(game, &game->candidate, bypass, 1);
    if (status != GPU_OK)
        return status;
    bool counters = gpu_check_bypass_stats(&game->renderer.stats, false);
    if (!counters || memcmp(&game->baseline, &game->candidate, sizeof(game->baseline)))
        return GPU_ERR_PICTURE;
    status = gpu_capture(game, &game->baseline, bypass | GPU_SHADOW, 1);
    if (status != GPU_OK)
        return status;
    uint32_t compare = GPU_CASCADES | GPU_SHADOW | GPU_FILTER;
    status = gpu_capture(game, &game->candidate, compare, 1);
    if (status != GPU_OK)
        return status;
    size_t tinted = gpu_changed(&game->baseline, &game->candidate, GPU_PIXELS);
    return gpu_report("debug tint changes", tinted > 0, tinted)
        ? GPU_OK : GPU_ERR_PICTURE;
}

static gpu_status_t gpu_check_ggx_receiver(game_t *game)
{
    assert(game != NULL);
    const size_t sample = GPU_SHADOW_Y * GPU_WIDTH + GPU_SHADOW_X;
    const unsigned shade = GPU_GGX_GROUND | GPU_SHADOW | GPU_CASCADES | GPU_FILTER;
    gpu_status_t status = gpu_capture(game, &game->baseline, GPU_OFF, 1);
    if (status != GPU_OK)
        return status;
    status = gpu_capture(game, &game->candidate, GPU_GGX_GROUND, 1);
    if (status != GPU_OK)
        return status;
    const uint8_t *base = game->baseline.pixels[sample];
    const uint8_t *test = game->candidate.pixels[sample];
    bool distinct = !gpu_is_same_color(base, test);
    status = gpu_capture(game, &game->baseline, shade, 1);
    if (status != GPU_OK)
        return status;
    int32_t drop = test[0] - base[0];
    status = gpu_capture(game, &game->candidate, shade | GPU_CASCADE_TINT, 1);
    if (status != GPU_OK)
        return status;
    bool tinted = !gpu_is_same_color(base, test);
    bool valid = distinct && tinted && drop >= GPU_MIN_RED_DROP;
    return gpu_report("GGX shadow and cascade tint, red drop", valid, drop > 0 ? (size_t)drop : 0)
        ? GPU_OK : GPU_ERR_PICTURE;
}

static gpu_status_t gpu_check_cascades(game_t *game)
{
    assert(game != NULL);
    gpu_status_t receiver = gpu_check_ggx_receiver(game);
    if (receiver != GPU_OK)
        return receiver;
    for (uint32_t count = SHADOW_MIN_CASCADES; count < SHADOW_MAX_CASCADES; count++) {
        game->cascade_count = count;
        gpu_status_t status = gpu_check_tiles(game);
        game->cascade_count = SHADOW_MAX_CASCADES;
        if (status != GPU_OK)
            return status;
    }
    static const int32_t offsets_m[] = {0, 200, 512, -1024};
    for (size_t i = 0; i < sizeof(offsets_m) / sizeof(offsets_m[0]); i++) {
        printf("Cascade offset %" PRId32 " m\n", offsets_m[i]);
        gpu_move_fixture(&game->scene, offsets_m[i]);
        gpu_status_t status = gpu_check_tiles(game);
        scene_update(&game->scene);
        if (status != GPU_OK)
            return status;
    }
    gpu_status_t status = gpu_raise_block(game);
    if (status != GPU_OK)
        return status;
    status = gpu_check_high_caster(game);
    scene_update(&game->scene);
    if (status != GPU_OK)
        return status;
    status = gpu_check_moving_lens(game);
    if (status != GPU_OK)
        return status;
    status = gpu_check_culling(game, GPU_LAST_TILE_Z_M, 1);
    if (status != GPU_OK)
        return status;
    return gpu_check_culling(game, GPU_OUTSIDE_Z_M, 0);
}

static void gpu_move_fixture(scene_t *scene, int32_t offset_m)
{
    assert(scene != NULL);
    mat4_t shift = mat_translate(vec_make((float)offset_m, 0, 0));
    for (size_t i = 0; i < scene->count; ++i) {
        scene_node_t *node = &scene->nodes[i];
        node->world = mat_mul(shift, node->world);
    }
}

static gpu_status_t gpu_check_high_caster(game_t *game)
{
    assert(game != NULL && game->cascade_count == SHADOW_MAX_CASCADES);
    gpu_status_t status = gpu_capture(game, &game->baseline, GPU_OFF, 1);
    if (status != GPU_OK)
        return status;
    status = gpu_capture(game, &game->candidate, GPU_SHADOW, 1);
    if (status != GPU_OK)
        return status;
    size_t sample = GPU_SHADOW_Y * GPU_WIDTH + GPU_SHADOW_X;
    bool clear = !memcmp(game->baseline.pixels[sample], game->candidate.pixels[sample], GPU_RGBA);
    unsigned effects = GPU_SHADOW | GPU_CASCADES | GPU_DEFAULT_TILE;
    status = gpu_capture(game, &game->candidate, effects, 1);
    if (status != GPU_OK)
        return status;
    bool resized = game->renderer.shadow_atlas_px == SHADOW_DEFAULT_SIZE * 2;
    bool shadow = gpu_check_shadow(game, 1, false);
    bool passed = gpu_report("caster 200 m up-light", clear && shadow, sample);
    bool atlas = gpu_report("default tile atlas width", resized,
                            (size_t)game->renderer.shadow_atlas_px);
    return passed && atlas ? GPU_OK : GPU_ERR_PICTURE;
}

static gpu_status_t gpu_check_moving_lens(game_t *game)
{
    assert(game != NULL && game->cascade_count == SHADOW_MAX_CASCADES);
    gpu_status_t status = gpu_draw_scene(game, GPU_SHADOW | GPU_CASCADES, 1);
    if (status != GPU_OK)
        return status;
    bool resized = game->renderer.shadow_atlas_px == SHADOW_DEFAULT_SIZE;
    if (!gpu_report("restored atlas width", resized, (size_t)game->renderer.shadow_atlas_px))
        return GPU_ERR_PICTURE;
    shadow_slice_t before = game->renderer.shadow_fit.slices[0];
    camera_t original = game->camera;
    game->camera.cfg.motion.motion_scale = 1;
    game->camera.motion.fov_rad = GPU_FOV_GAIN_RAD;
    status = gpu_draw_scene(game, GPU_SHADOW | GPU_CASCADES, 1);
    game->camera = original;
    if (status != GPU_OK)
        return status;
    shadow_slice_t after = game->renderer.shadow_fit.slices[0];
    bool wider = after.radius_m > before.radius_m && after.far_m == before.far_m;
    return gpu_report("chase field of view widens shadow tiles", wider, game->cascade_count)
        ? GPU_OK : GPU_ERR_PICTURE;
}

static gpu_status_t gpu_check_culling(game_t *game, float ridge_z_m, uint64_t ridge_draws)
{
    assert(game != NULL && game->cascade_count == SHADOW_MAX_CASCADES);
    assert(ridge_draws <= 1);
    size_t ridge = NN_NONE;
    scene_status_t found = scene_resolve_ref(&game->scene, &ridge, game->ground);
    if (found != SCENE_OK)
        return GPU_ERR_SCENE;
    game->scene.nodes[ridge].world = mat_translate(vec_make(0, 0, ridge_z_m));
    gpu_status_t status = gpu_draw_scene(game, GPU_OFF, 1);
    uint64_t visible = game->renderer.stats.draw_calls;
    if (status == GPU_OK)
        status = gpu_draw_scene(game, GPU_SHADOW | GPU_CASCADES, 1);
    scene_update(&game->scene);
    if (status != GPU_OK)
        return status;
    /* The block remains inside all four caster volumes. */
    uint64_t total = game->renderer.stats.draw_calls;
    if (total < visible)
        return GPU_ERR_PICTURE;
    uint64_t expected = SHADOW_MAX_CASCADES + ridge_draws;
    bool passed = gpu_report("caster draws with culled ridge", total - visible == expected,
                             (size_t)(total - visible));
    return passed ? GPU_OK : GPU_ERR_PICTURE;
}
