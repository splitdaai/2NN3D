/* render_inspector.c overlays the selected scene node on the completed main view. */

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "nn3d/color.h"
#include "nn3d/render.h"

enum {
    INSPECTOR_TITLE, INSPECTOR_MESH, INSPECTOR_POSITION, INSPECTOR_SURFACE,
    INSPECTOR_TINT, INSPECTOR_LIGHT, INSPECTOR_FACTORS, INSPECTOR_FRAME, INSPECTOR_ROWS,
    INSPECTOR_ROW_CELLS = HUD_ROWS + 3,
    INSPECTOR_MARGIN = 5,
    INSPECTOR_PADDING = 5,
    INSPECTOR_MARKER = 3,
    INSPECTOR_INSET = 1,
    INSPECTOR_CHIP_WIDTH = 2 * INSPECTOR_PADDING,
    INSPECTOR_MIN_CHARS = 28
};

static const hud_layout_cfg_t INSPECTOR_LAYOUT = {
    .reference_width = 480, .reference_height = 270, .user_scale = 1
};
static const vec3_t INSPECTOR_PANEL = {0.045f, 0.079f, 0.13f};
static const vec3_t INSPECTOR_ACCENT = {0.31f, 0.97f, 0.83f};
static const vec3_t INSPECTOR_TEXT = {0.87f, 0.92f, 1};

/* Rows are terminated HUD strings. Pixel size is in drawable pixels. */
typedef struct {
    char rows[INSPECTOR_ROWS][HUD_MAX_CHARS + 1];
    hud_view_t view;
    float pixel;
    hud_rect_t bounds;
    vec3_t tint;
} inspector_panel_t;

/* Derive the diagnostic labels from one borrowed sample. Reject unprintable rows. */
static bool inspector_describe(inspector_panel_t *panel, const inspector_t *sample,
                               const perf_render_t *stats);

/* Name the selected node's main-view queue membership. */
static const char *inspector_work(const inspector_t *sample);

/* Describe the borrowed material, including the active alpha policy. */
static bool inspector_surface(inspector_panel_t *panel, const inspector_t *sample);

/* Fit the required rows to the bottom-right corner in whole pixels. */
static void inspector_layout(inspector_panel_t *panel, const hud_layout_t *layout);

/* Submit the borrowed panel through the existing HUD. Propagate submission failures. */
static render_status_t inspector_panel(renderer_t *renderer, const inspector_panel_t *panel);

/* Project the selected world origin in the unchanged camera. Report invalid input. */
static render_status_t inspector_project(const render_pass_t *pass, hud_marker_t *marker,
                                          const hud_layout_t *layout, vec3_t position);

/* Mark the projected location or its clamped edge. Propagate HUD errors. */
static render_status_t inspector_mark(renderer_t *renderer, const inspector_panel_t *panel,
                                      hud_marker_t marker);

render_status_t render_draw_inspector(renderer_t *renderer, inspector_t *inspector,
                                      const render_pass_t *pass, inspector_step_t step)
{
    if (!renderer || !pass || !pass->camera)
        return RENDER_ERR_ARG;
    inspector_panel_t panel = {.view = {pass->width_px, pass->height_px, 1}};
    hud_layout_t layout = {0};
    if (hud_layout_init(&layout, panel.view, INSPECTOR_LAYOUT) != HUD_OK ||
        inspector_sample(inspector, pass->scene, &renderer->queue, step) != INSPECTOR_OK)
        return RENDER_ERR_ARG;
    if (nn_ref_is_none(inspector->selected))
        return RENDER_OK;
    if (!inspector_describe(&panel, inspector, &renderer->stats))
        return RENDER_ERR_LIMIT;
    inspector_layout(&panel, &layout);
    hud_marker_t marker = {0};
    render_status_t status = inspector_project(pass, &marker, &layout, inspector->position);
    if (status != RENDER_OK)
        return status;
    status = inspector_panel(renderer, &panel);
    return status == RENDER_OK ? inspector_mark(renderer, &panel, marker) : status;
}

static bool inspector_describe(inspector_panel_t *panel, const inspector_t *sample,
                               const perf_render_t *stats)
{
    assert(panel && sample);
    assert(stats && !nn_ref_is_none(sample->selected));
    char parent[HUD_MAX_CHARS + 1] = "ROOT";
    if (sample->parent != NN_NONE) {
        int used = snprintf(parent, sizeof(parent), "PARENT %zu", sample->parent);
        if (used < 0 || (size_t)used >= sizeof(parent))
            return false;
    }
    size_t bytes = sizeof(panel->rows[0]);
    vec3_t point = sample->position;
    int title = snprintf(panel->rows[INSPECTOR_TITLE], bytes, "NODE %zu   %s",
                         sample->selected.slot, parent);
    int mesh = snprintf(panel->rows[INSPECTOR_MESH], bytes, "%s   %" PRId32 " TRIS",
                        inspector_work(sample), sample->triangles);
    int position = snprintf(panel->rows[INSPECTOR_POSITION], bytes, "XYZ  %.5G  %.5G  %.5G",
                            point.x, point.y, point.z);
    int frame = snprintf(panel->rows[INSPECTOR_FRAME], bytes,
                         "FRAME  %" PRIu64 " DRAWS   %" PRIu64 " TRIS",
                         stats->draw_calls, stats->triangles);
    return (size_t)title < bytes && (size_t)mesh < bytes && (size_t)position < bytes &&
           (size_t)frame < bytes && inspector_surface(panel, sample);
}

static const char *inspector_work(const inspector_t *sample)
{
    assert(sample);
    if (!sample->visible)
        return "HIDDEN";
    if (!sample->colour)
        return sample->caster ? "CASTER ONLY" : "CULLED";
    return sample->caster ? "COLOUR / CASTER" : "COLOUR";
}

static bool inspector_surface(inspector_panel_t *panel, const inspector_t *sample)
{
    assert(panel && sample);
    const scene_material_t *material = &sample->material;
    vec3_t tint = material->tint;
    panel->tint = vec_make(color_linear_to_srgb(tint.x), color_linear_to_srgb(tint.y),
                           color_linear_to_srgb(tint.z));
    const char *mode = material->blend == SCENE_CUTOUT ? "CUTOUT" : "OPAQUE";
    if (material->blend == SCENE_BLENDED)
        mode = "BLEND";
    size_t bytes = sizeof(panel->rows[0]);
    int surface = snprintf(panel->rows[INSPECTOR_SURFACE], bytes, "%s   %s   TEX %" PRIu32,
                           material->ggx ? "GGX" : "LAMBERT", mode, sample->texture);
    int colour = snprintf(panel->rows[INSPECTOR_TINT], bytes, "TINT  %.3G  %.3G  %.3G",
                          tint.x, tint.y, tint.z);
    vec3_t glow = material->emissive;
    int light = snprintf(panel->rows[INSPECTOR_LIGHT], bytes, "GLOW  %.3G  %.3G  %.3G X %.3G",
                         glow.x, glow.y, glow.z, material->emissive_strength);
    int factors = snprintf(panel->rows[INSPECTOR_FACTORS], bytes, "METAL %.3G   ROUGH %.3G",
                           material->metallic, material->roughness);
    if (!material->ggx)
        panel->rows[INSPECTOR_FACTORS][0] = 0;
    return (size_t)surface < bytes && (size_t)colour < bytes && (size_t)light < bytes &&
           (size_t)factors < bytes;
}

static void inspector_layout(inspector_panel_t *panel, const hud_layout_t *layout)
{
    assert(panel && layout);
    assert(layout->density == 1);
    size_t longest = INSPECTOR_MIN_CHARS;
    for (size_t i = 0; i < INSPECTOR_ROWS; ++i) {
        size_t length = strlen(panel->rows[i]);
        if (i == INSPECTOR_TITLE)
            length += INSPECTOR_PADDING;
        if (length > longest)
            longest = length;
    }
    float pixel = hud_pixel_size(layout, 1);
    float width = (float)(longest * HUD_ADVANCE + 2 * INSPECTOR_PADDING) * pixel;
    float height = (INSPECTOR_ROWS * INSPECTOR_ROW_CELLS + 2 * INSPECTOR_PADDING) * pixel;
    panel->pixel = pixel;
    panel->bounds = (hud_rect_t){
        .x = layout->width - width - (float)INSPECTOR_MARGIN * pixel,
        .y = layout->height - height - (float)INSPECTOR_MARGIN * pixel,
        .width = width, .height = height
    };
}

static render_status_t inspector_panel(renderer_t *renderer, const inspector_panel_t *panel)
{
    assert(renderer && panel);
    assert(panel->pixel > 0);
    hud_view_t view = panel->view;
    hud_rect_t box = panel->bounds;
    render_status_t status = render_draw_hud_rect(renderer, view, box, INSPECTOR_PANEL);
    if (status != RENDER_OK)
        return status;
    float padding = (float)INSPECTOR_PADDING * panel->pixel;
    hud_text_style_t style = {.x = box.x + padding, .y = box.y + padding,
                              .pixel_size = panel->pixel};
    float width = (float)INSPECTOR_CHIP_WIDTH * panel->pixel;
    hud_rect_t chip = {.x = box.x + box.width - padding - width, .y = style.y,
                       .width = width, .height = (float)HUD_ROWS * panel->pixel};
    status = render_draw_hud_rect(renderer, view, chip, panel->tint);
    if (status != RENDER_OK)
        return status;
    for (size_t i = 0; i < INSPECTOR_ROWS; ++i) {
        style.color = i == INSPECTOR_TITLE ? INSPECTOR_ACCENT : INSPECTOR_TEXT;
        status = render_draw_hud_text(renderer, view, panel->rows[i], style);
        if (status != RENDER_OK)
            return status;
        style.y += (float)INSPECTOR_ROW_CELLS * panel->pixel;
    }
    return RENDER_OK;
}

static render_status_t inspector_project(const render_pass_t *pass, hud_marker_t *marker,
                                          const hud_layout_t *layout, vec3_t position)
{
    assert(pass && pass->camera && marker);
    assert(layout && layout->height > 0);
    mat4_t view = {0};
    mat4_t projection = {0};
    float aspect = layout->width / layout->height;
    if (camera_view(pass->camera, pass->scene, &view) != CAMERA_OK ||
        camera_projection(pass->camera, &projection, aspect) != CAMERA_OK)
        return RENDER_ERR_CAMERA;
    hud_marker_view_t lens = {.clip = mat_mul(projection, view)};
    return hud_project(marker, layout, lens, position) == HUD_OK ? RENDER_OK : RENDER_ERR_ARG;
}

static render_status_t inspector_mark(renderer_t *renderer, const inspector_panel_t *panel,
                                      hud_marker_t marker)
{
    assert(renderer && panel);
    assert(panel->pixel > 0);
    float half = (float)INSPECTOR_MARKER * panel->pixel;
    hud_rect_t dot = {.x = marker.x - half, .y = marker.y - half,
                      .width = half * 2, .height = half * 2};
    render_status_t status = render_draw_hud_rect(renderer, panel->view, dot, INSPECTOR_PANEL);
    if (status != RENDER_OK)
        return status;
    float inset = (float)INSPECTOR_INSET * panel->pixel;
    dot.x += inset;
    dot.y += inset;
    dot.width -= inset * 2;
    dot.height -= inset * 2;
    vec3_t colour = marker.clamped ? INSPECTOR_TEXT : INSPECTOR_ACCENT;
    return render_draw_hud_rect(renderer, panel->view, dot, colour);
}
