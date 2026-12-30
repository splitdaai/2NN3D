/* The flight chart configures an overhead view of the current course and pilot. */

#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "chart.h"

enum {
    CHART_DOTS = 16,
    CHART_ITEMS = SPACESHIP_GATE_COUNT * CHART_DOTS + 1
};

static const float CHART_RADIUS_M = 126;
static const float CHART_AHEAD_M = 64;
static const float CHART_DOT_M = 1.8f;
static const float CHART_PILOT_M = 6;
static const float CHART_TURN = 6.2831853f;
static const vec3_t CHART_NEXT = {1, 0.64f, 0.19f};
static const vec3_t CHART_PASSED = {0.16f, 0.78f, 0.60f};
static const vec3_t CHART_LATER = {0.29f, 0.53f, 0.84f};

/* mesh_cpu_t also describes mutable loader storage. This borrowed model is immutable. */
static mesh_vertex_t arrow[] = {
    {.px = -1, .pz = 1, .ny = 1}, {.px = 1, .pz = 1, .ny = 1},
    {.pz = -2, .ny = 1}
};
static uint32_t corners[] = {0, 1, 2};
static const mesh_cpu_t CHART_ARROW = {
    .vertices = arrow, .indices = corners,
    .vertex_count = MESH_TRIANGLE_CORNERS, .index_count = MESH_TRIANGLE_CORNERS
};

/* Copy the immutable route glyphs relative to the current scene origin. */
static bool chart_gates(instance_t *items, const spaceship_route_t *route,
                        const scene_t *display, size_t next);

/* Configure a ring of inward facing markers at a local checkpoint. */
static void chart_ring(instance_t *items, vec3_t center, vec3_t tint);

/* Overhead orthographic view. The pilot stays in the lower half with north at the top. */
static web_instances_view_t chart_view(vec3_t position);

bool chart_present(web_inset_t *inset, const spaceship_course_t *course,
                   const scene_t *display, const spaceship_pilot_t *pilot)
{
    assert(inset && course && display && pilot);
    instance_t items[CHART_ITEMS] = {0};
    vec3_t position = {0};
    vec3_t angles = {0};
    if (!chart_gates(items, &course->route, display, pilot->run.next) ||
        scene_world_position(display, &position, course->ship) != SCENE_OK ||
        scene_euler(display, &angles, course->ship) != SCENE_OK)
        return false;
    position.y = 1;
    items[CHART_ITEMS - 1] = (instance_t){
        .position = position, .yaw_rad = angles.y, .scale = CHART_PILOT_M, .tint = {1, 1, 1}
    };
    const web_instances_view_t view = chart_view(position);
    const web_inset_rect_t rect = {
        .x = CHART_MARGIN_PX, .y = CHART_MARGIN_PX, .width = CHART_SIZE_PX, .height = CHART_SIZE_PX
    };
    return web_inset_draw(inset, rect, &view, items) == WEB_INSET_OK;
}

bool chart_label(renderer_t *renderer, hud_view_t view, const spaceship_route_t *route,
                 const spaceship_pilot_t *pilot)
{
    enum { CHART_LABEL_BYTES = 24, CHART_PADDING_PX = 10, CHART_TEXT_PX = 2 };
    static const float display_limit_m = 9999;
    static const float level_m = 0.5f;
    assert(renderer && route && pilot);
    assert(view.scale > 0 && pilot->run.next <= SPACESHIP_GATE_COUNT);
    size_t next = pilot->run.next;
    char text[CHART_LABEL_BYTES] = "COURSE COMPLETE";
    if (next < SPACESHIP_GATE_COUNT) {
        vec3_t delta = vec_sub(route->records[next].center, pilot->state.motion.position);
        const char *guide = delta.y < 0 ? "DOWN" : "UP";
        float height = fabsf(delta.y);
        float distance = vec_length(delta);
        if (distance > display_limit_m || height > display_limit_m)
            return true;
        const char *format = height < level_m ? "G%zu  %.0fM  LEVEL" : "G%zu  %.0fM  %s %.0fM";
        int bytes = snprintf(text, sizeof(text), format, next + 1, distance, guide, height);
        if (bytes <= 0 || (size_t)bytes >= sizeof(text))
            return false;
    }
    const int32_t inset = CHART_MARGIN_PX + CHART_PADDING_PX;
    const int32_t top = view.height_px - inset - CHART_TEXT_PX * HUD_ROWS;
    hud_text_style_t style = {
        .x = (float)inset / view.scale, .y = (float)top / view.scale,
        .pixel_size = (float)CHART_TEXT_PX / view.scale, .color = {0.68f, 0.84f, 0.96f}
    };
    return render_draw_hud_text(renderer, view, text, style) == RENDER_OK;
}

bool chart_init(web_inset_t *inset, bool request_gpu)
{
    return web_inset_init(inset, &CHART_ARROW, CHART_ITEMS, request_gpu) == WEB_INSET_OK;
}

static bool chart_gates(instance_t *items, const spaceship_route_t *route,
                        const scene_t *display, size_t next)
{
    assert(items && route && display);
    assert(next <= SPACESHIP_GATE_COUNT);
    for (size_t i = 0; i < SPACESHIP_GATE_COUNT; ++i) {
        vec3_t point = route->records[i].center;
        scene_point_t absolute = {.x = point.x, .z = point.z};
        vec3_t center = {0};
        if (scene_to_local(display, &center, absolute) != SCENE_OK)
            return false;
        vec3_t tint = i < next ? CHART_PASSED : CHART_LATER;
        chart_ring(items + i * CHART_DOTS, center, i == next ? CHART_NEXT : tint);
    }
    return true;
}

static void chart_ring(instance_t *items, vec3_t center, vec3_t tint)
{
    assert(items);
    for (size_t i = 0; i < CHART_DOTS; ++i) {
        float angle = CHART_TURN * (float)i / (float)CHART_DOTS;
        vec3_t radial = vec_make(sinf(angle), 0, cosf(angle));
        items[i] = (instance_t){
            .position = vec_add(center, vec_scale(radial, SPACESHIP_GATE_RADIUS_M)),
            .yaw_rad = angle, .scale = CHART_DOT_M, .tint = tint
        };
    }
}

static web_instances_view_t chart_view(vec3_t position)
{
    float unit = 1 / CHART_RADIUS_M;
    mat4_t projection = {.m = {
        unit, 0, 0, 0,
        0, 0, -unit, 0,
        0, -unit, 0, 0,
        -position.x * unit, (position.z - CHART_AHEAD_M) * unit, 0, 1
    }};
    return (web_instances_view_t){
        .view_proj = projection, .clear = {0.03f, 0.06f, 0.12f}, .ambient = 1
    };
}
