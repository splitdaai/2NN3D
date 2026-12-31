/* draw_queue.c: one fixed-capacity view and caster list, ordered without device calls. */

#include <assert.h>
#include <math.h>
#include <string.h>

#include "nn3d/animation.h"
#include "nn3d/draw_queue.h"
#include "draw_occlusion.h"
#include "scene_internal.h"

enum { DRAW_LAYER_BIT = 63, DRAW_NAME_BITS = 32, DRAW_FOCAL_Y = MAT_ORDER + 1 };
enum { DRAW_SLOTS = 2 * SCENE_MAX_NODES };
static const uint64_t DRAW_BLEND = UINT64_C(1) << DRAW_LAYER_BIT;
/* Multiplication by the fractional golden ratio spreads sequential and strided names. */
static const uint32_t DRAW_HASH = UINT32_C(2654435769);
static const float DRAW_HALF = 0.5f;
static const float DRAW_BAND = 0.05f;
/* The main gust has the same phase as the first wave of the instanced grass. */
static const double DRAW_WIND_X_RAD_M = 1.7;
static const double DRAW_WIND_Z_RAD_M = 0.8;
static const double DRAW_WIND_RAD_S = 2.2;

typedef struct {
    mat4_t clip;
    draw_view_t view;
    float focal_px;
    const scene_node_t *nodes;
    uint32_t owners[DRAW_SLOTS];
} draw_frame_t;

/* All levels share this conservative sphere in view space. */
typedef struct {
    vec3_t centre;
    float radius_m;
    float focal_px;
    mat4_t model;
} draw_bounds_t;

/* Build the ordered list on a miss. An invalid scene or view leaves an empty queue. */
static draw_status_t draw_build(draw_queue_t *queue, const scene_t *scene, draw_view_t view);

/* Match rigid inputs to the ordered commands still in the supplied queue. */
static bool draw_has_recording(const draw_queue_t *queue, const scene_t *scene,
                               const draw_view_t *view);

/* Check a slot against its last snapshot, including draws outside the previous frustum. */
static bool draw_is_unchanged(const draw_source_t *source, const scene_node_t *node);

/* Commit a successful rigid collection. Mutable detail descriptors bypass recording. */
static void draw_record(draw_queue_t *queue, const scene_t *scene, const draw_view_t *view);

/* Capture the slot's exact inputs without retaining any borrowed descriptors. */
static void draw_save_source(draw_source_t *source, const scene_node_t *node);

/* Apply an optional world-space shear about a local root plane to a presentation copy. */
static bool draw_wind(mat4_t *model, const scene_detail_t *detail, const draw_view_t *view);

/* True for a borrowed node eligible for collection before frustum or size tests. */
static bool draw_has_drawable(const scene_node_t *node);

/* Convert a borrowed projection to the focal length in drawable pixels. */
static float draw_focal_px(const draw_view_t *view);

/* Project an error at the closest possible depth and largest off-axis angle. */
static float draw_pixels_per_m(draw_bounds_t bounds, float scale);

/* Compare either projected radius or local pixel density to one authored transition. */
static float draw_threshold(const scene_detail_t *detail, size_t transition);

/* Index the borrowed palettes in the required queue. Reject mismatched or stale references. */
static draw_status_t draw_index_skins(draw_queue_t *queue, const scene_t *scene,
                                      const draw_view_t *view);

/* Check each level of a live node against a required palette before indexing it. */
static bool draw_is_skin_valid(const scene_node_t *node, const draw_skin_t *skin);

/* Append at most one draw to the required list. Reject a malformed borrowed descriptor. */
static draw_status_t draw_gather(draw_queue_t *queue, const scene_node_t *node, size_t index,
                                 draw_frame_t *frame);

/* Retain the exact clip transform used for culling in optional command storage. */
static mat4_t draw_clip(const draw_frame_t *frame, mat4_t model, size_t index);

/* Build the key from the mesh actually submitted, recording the first opaque texture use. */
static draw_key_t draw_sort_key(draw_frame_t *frame, size_t index, mesh_t mesh, float depth_m);

/* Number opaque textures on first use. A layer with equal depth then depends on the
 * scene instead of the driver's texture allocation order. */
static uint32_t draw_texture_order(draw_frame_t *frame, size_t index);

/* Bound all meshes and copies in the current pose. Negative rejects an invalid detail. */
static float draw_radius(const scene_node_t *node, const draw_skin_t *skin);

/* Select a shared colour/shadow mesh in live storage. False means culled. */
static bool draw_select_mesh(draw_history_t *history, mesh_t *mesh, const scene_node_t *node,
                             draw_bounds_t bounds);

/* Test a finite positive cutoff in view space without taking a square root. */
static bool draw_is_distant(vec3_t centre, float limit_m);

/* Bound the largest scale exactly for perpendicular transformed axes. */
static float draw_scale(mat4_t world);

/* Refresh history by value. Return the prior level only for the same node and preset. */
static size_t draw_previous_level(draw_history_t *history, const scene_node_t *node);

/* Insert one entry stably into required storage with at least one spare slot. */
static void draw_insert(draw_queue_t *queue, draw_entry_t entry);

/* Locate the first greater key in the required list. Equal keys retain scene order. */
static size_t draw_upper_bound(const draw_queue_t *queue, draw_key_t key);

/* Order opaque state first, transparent depth first. */
static bool draw_is_before(draw_key_t a, draw_key_t b);

float draw_radius_px(vec3_t centre, float radius_m, float focal_px)
{
    double z = -(double)centre.z;
    if (z <= radius_m)
        return INFINITY;
    double span = (z - radius_m) * (z + radius_m);
    double radial = (double)centre.x * centre.x + (double)centre.y * centre.y;
    return (float)((double)radius_m * focal_px * sqrt(span + radial) / span);
}

size_t draw_level(const scene_detail_t *detail, size_t previous, float projected)
{
    if (!scene_has_valid_lod_range(detail))
        return 0;
    bool known = previous >= detail->finest && previous <= detail->count;
    float band = known ? DRAW_BAND : 0;
    size_t level = known ? previous : detail->finest;
    while (level < detail->count && projected < draw_threshold(detail, level) * (1 - band)) {
        ++level;
    }
    while (level > detail->finest && projected > draw_threshold(detail, level - 1) * (1 + band)) {
        --level;
    }
    return level;
}

size_t draw_preview_level(const scene_node_t *node, const draw_view_t *view)
{
    if (!node || !draw_has_drawable(node) || !view || view->height_px <= 0 ||
        !scene_has_valid_lod_range(node->detail) || !node->detail->cache)
        return SCENE_MAX_LODS;
    float focal = draw_focal_px(view);
    if (!isfinite(focal) || focal <= 0)
        return SCENE_MAX_LODS;
    mat4_t model = node->world;
    if (node->detail->wind_response > 0 && !draw_wind(&model, node->detail, view))
        return SCENE_MAX_LODS;
    float radius = draw_radius(node, NULL);
    mat4_t clip = mat_mul(view->projection, view->view);
    if (radius < 0 || !mat_is_sphere_visible(mat_mul(clip, model), radius))
        return SCENE_MAX_LODS;
    draw_bounds_t bounds = {
        .centre = mat_mul_point(view->view, mat_translation(node->world)),
        .radius_m = radius, .focal_px = focal, .model = node->world
    };
    draw_history_t preview = {0};
    mesh_t mesh = node->mesh;
    if (!draw_select_mesh(&preview, &mesh, node, bounds))
        return SCENE_MAX_LODS;
    return preview.requested;
}

static float draw_threshold(const scene_detail_t *detail, size_t transition)
{
    assert(detail && transition < detail->count);
    const scene_lod_t *lod = &detail->levels[transition];
    return detail->cache ? detail->max_error_px / lod->error_m : lod->below_px;
}

draw_status_t draw_collect(draw_queue_t *queue, const scene_t *scene, draw_view_t view)
{
    if (!queue)
        return DRAW_ERR_ARG;
    if (view.occluder)
        view.commands = NULL;
    if (view.commands && scene && draw_has_recording(queue, scene, &view)) {
        view.commands->replays++;
        return DRAW_OK;
    }
    queue->recording = 0;
    if (view.commands)
        view.commands->queue = 0;
    draw_status_t status = draw_build(queue, scene, view);
    if (status == DRAW_OK && view.commands && !view.skin_count)
        draw_record(queue, scene, &view);
    return status;
}

static draw_status_t draw_build(draw_queue_t *queue, const scene_t *scene, draw_view_t view)
{
    assert(queue && !queue->recording);
    queue->count = 0;
    if (!scene || scene->count > SCENE_MAX_NODES || view.height_px <= 0)
        return DRAW_ERR_ARG;
    float focal = draw_focal_px(&view);
    if (!isfinite(focal) || focal <= 0)
        return DRAW_ERR_ARG;
    draw_status_t indexed = draw_index_skins(queue, scene, &view);
    if (indexed != DRAW_OK)
        return indexed;
    draw_frame_t frame = {
        .nodes = scene->nodes,
        .clip = mat_mul(view.projection, view.view), .view = view, .focal_px = focal
    };
    for (size_t i = 0; i < scene->count; ++i) {
        size_t before = queue->count;
        draw_status_t status = draw_gather(queue, &scene->nodes[i], i, &frame);
        if (status != DRAW_OK) {
            queue->count = 0;
            return status;
        }
        /* Off-camera casters still submit a mesh and keep their level. */
        if (queue->count == before)
            queue->history[i].generation = 0;
    }
    assert(queue->count <= scene->count);
    if (view.occluder)
        draw_occlude(queue, scene, &view, frame.clip);
    return DRAW_OK;
}

static float draw_focal_px(const draw_view_t *view)
{
    assert(view && view->height_px > 0);
    return view->projection.m[DRAW_FOCAL_Y] * (float)view->height_px * DRAW_HALF;
}

static bool draw_has_recording(const draw_queue_t *queue, const scene_t *scene,
                               const draw_view_t *view)
{
    assert(queue && scene && view && view->commands);
    const draw_commands_t *record = view->commands;
    if (queue->recording != (uintptr_t)record || record->queue != (uintptr_t)queue)
        return false;
    if (scene->count > SCENE_MAX_NODES || record->count != scene->count || view->skin_count ||
        record->shadows != view->shadows || record->program != view->program ||
        record->height_px != view->height_px ||
        memcmp(record->view.m, view->view.m, sizeof(record->view.m)) ||
        memcmp(record->projection.m, view->projection.m, sizeof(record->projection.m)))
        return false;
    for (size_t i = 0; i < scene->count; ++i) {
        if (!draw_is_unchanged(&record->sources[i], &scene->nodes[i]))
            return false;
    }
    return true;
}

static bool draw_is_unchanged(const draw_source_t *source, const scene_node_t *node)
{
    assert(source && node);
    if (!node->occupied || !node->visible)
        return source->generation == 0;
    return node->generation && !node->detail && source->generation == node->generation &&
           !memcmp(source->world.m, node->world.m, sizeof(source->world.m)) &&
           !memcmp(source->mesh, &node->mesh, sizeof(source->mesh)) &&
           !memcmp(source->texture, &node->texture, sizeof(source->texture)) &&
           !memcmp(source->material, &node->material, sizeof(source->material));
}

static void draw_record(draw_queue_t *queue, const scene_t *scene, const draw_view_t *view)
{
    assert(queue && scene && view && view->commands);
    assert(scene->count <= SCENE_MAX_NODES && view->skin_count == 0);
    draw_commands_t *record = view->commands;
    for (size_t i = 0; i < scene->count; ++i) {
        const scene_node_t *node = &scene->nodes[i];
        if (node->occupied && (node->detail || !node->generation))
            return;
        draw_save_source(&record->sources[i], node);
    }
    record->count = scene->count;
    record->view = view->view;
    record->projection = view->projection;
    record->height_px = view->height_px;
    record->program = view->program;
    record->shadows = view->shadows;
    record->queue = (uintptr_t)queue;
    queue->recording = (uintptr_t)record;
}

static void draw_save_source(draw_source_t *source, const scene_node_t *node)
{
    assert(source && node);
    source->generation = 0;
    if (!node->occupied || !node->visible)
        return;
    assert(node->generation && !node->detail);
    source->generation = node->generation;
    source->world = node->world;
    memcpy(source->mesh, &node->mesh, sizeof(source->mesh));
    memcpy(source->texture, &node->texture, sizeof(source->texture));
    memcpy(source->material, &node->material, sizeof(source->material));
}

static draw_status_t draw_index_skins(draw_queue_t *queue, const scene_t *scene,
                                      const draw_view_t *view)
{
    assert(queue && scene && view);
    assert(scene->count <= SCENE_MAX_NODES);
    memset(queue->skin_by_slot, 0, sizeof(queue->skin_by_slot));
    if (view->skin_count > scene->count || (view->skin_count && !view->skins))
        return DRAW_ERR_ARG;
    for (size_t i = 0; i < view->skin_count; ++i) {
        const draw_skin_t *skin = &view->skins[i];
        size_t slot = NN_NONE;
        scene_status_t status = scene_resolve_ref(scene, &slot, skin->node);
        if (status != SCENE_OK || queue->skin_by_slot[slot])
            return DRAW_ERR_ARG;
        if (!draw_is_skin_valid(&scene->nodes[slot], skin))
            return DRAW_ERR_ARG;
        queue->skin_by_slot[slot] = i + 1;
    }
    return DRAW_OK;
}

static bool draw_is_skin_valid(const scene_node_t *node, const draw_skin_t *skin)
{
    assert(node && skin);
    if (!skin->matrices || !skin->count || !node->mesh.skin_vbo ||
        node->mesh.joint_count != skin->count)
        return false;
    const scene_detail_t *detail = node->detail;
    if (!detail)
        return true;
    if (!scene_has_valid_lod_range(detail) || detail->cache)
        return false;
    for (size_t i = 0; i < detail->count; ++i) {
        mesh_t mesh = detail->levels[i].mesh;
        if (!mesh.skin_vbo || mesh.joint_count != skin->count)
            return false;
    }
    return true;
}

static bool draw_has_drawable(const scene_node_t *node)
{
    assert(node);
    if (!node->occupied || !node->visible || !mesh_is_live(node->mesh) || !node->texture.id)
        return false;
    return node->material.blend != SCENE_BLENDED || node->material.opacity != 0;
}

static draw_status_t draw_gather(draw_queue_t *queue, const scene_node_t *node, size_t index,
                                 draw_frame_t *frame)
{
    assert(queue && node && frame);
    assert(index < SCENE_MAX_NODES);
    if (!draw_has_drawable(node))
        return DRAW_OK;
    bool blend = node->material.blend == SCENE_BLENDED;
    size_t palette = queue->skin_by_slot[index];
    const draw_skin_t *skin = palette ? &frame->view.skins[palette - 1] : NULL;
    mat4_t model = node->world;
    if (node->detail && node->detail->wind_response > 0 &&
        !draw_wind(&model, node->detail, &frame->view))
        return DRAW_ERR_ARG;
    float radius = draw_radius(node, skin);
    if (radius < 0)
        return DRAW_ERR_ARG;
    bool caster = frame->view.shadows && !blend && !node->material.no_shadow;
    bool visible = mat_is_sphere_visible(draw_clip(frame, model, index), radius);
    if (!visible && !caster)
        return DRAW_OK;
    /* Wind changes visibility, but distance and detail follow the unbent node. */
    draw_bounds_t bounds = {
        .centre = mat_mul_point(frame->view.view, mat_translation(node->world)),
        .radius_m = radius, .focal_px = frame->focal_px, .model = node->world
    };
    mesh_t mesh = node->mesh;
    bool keep = draw_select_mesh(&queue->history[index], &mesh, node, bounds);
    if (!keep)
        return DRAW_OK;
    draw_key_t key = draw_sort_key(frame, index, mesh, -bounds.centre.z);
    draw_entry_t entry = {.key = key, .node = index, .mesh = mesh, .radius_m = radius,
                          .model = model, .visible = visible, .caster = caster};
    draw_insert(queue, entry);
    return DRAW_OK;
}

static mat4_t draw_clip(const draw_frame_t *frame, mat4_t model, size_t index)
{
    assert(frame && index < SCENE_MAX_NODES);
    draw_commands_t *commands = frame->view.commands;
    mat4_t clip = mat_mul(frame->clip, model);
    if (commands) {
        assert(!commands->queue);
        commands->clips[index] = clip;
    }
    return clip;
}

static draw_key_t draw_sort_key(draw_frame_t *frame, size_t index, mesh_t mesh, float depth_m)
{
    assert(frame && index < SCENE_MAX_NODES);
    const scene_node_t *node = &frame->nodes[index];
    bool blend = node->material.blend == SCENE_BLENDED;
    draw_key_t key = {
        .layer_program = (blend ? DRAW_BLEND : 0) | frame->view.program,
        .texture_mesh = ((uint64_t)node->texture.id << DRAW_NAME_BITS) | mesh.vao,
        .depth_m = depth_m
    };
    if (!blend)
        key.texture_order = draw_texture_order(frame, index);
    return key;
}

static bool draw_wind(mat4_t *model, const scene_detail_t *detail, const draw_view_t *view)
{
    assert(model && detail && view);
    vec3_t direction = view->wind_dir;
    if (!isfinite(direction.x) || !isfinite(direction.y) || !isfinite(direction.z) ||
        !isfinite(view->wind_time_s) || !isfinite(view->wind_strength_m) ||
        view->wind_strength_m < 0)
        return false;
    double length = hypot(direction.x, direction.z);
    if (length == 0 || view->wind_strength_m == 0)
        return true;
    vec3_t origin = mat_translation(*model);
    vec3_t up = mat_up_axis(*model);
    vec3_t root = vec_add(origin, vec_scale(up, detail->wind_root_m));
    double phase = DRAW_WIND_X_RAD_M * root.x + DRAW_WIND_Z_RAD_M * root.z +
                   DRAW_WIND_RAD_S * view->wind_time_s;
    double slope = sin(phase) * view->wind_strength_m * detail->wind_response *
                   vec_length(up) / length;
    /* Adding d to the Y column and subtracting rootY * d from the translation
     * leaves every point on the root plane fixed, including after yaw and scaling. */
    vec3_t delta = vec_make((float)(slope * direction.x), 0, (float)(slope * direction.z));
    vec3_t shifted = vec_sub(origin, vec_scale(delta, detail->wind_root_m));
    *model = mat_replace_translation(*model, shifted);
    model->m[MAT_ORDER] += delta.x;
    model->m[MAT_ORDER + 2] += delta.z;
    return isfinite(shifted.x) && isfinite(shifted.z) &&
           isfinite(model->m[MAT_ORDER]) && isfinite(model->m[MAT_ORDER + 2]);
}

static uint32_t draw_texture_order(draw_frame_t *frame, size_t index)
{
    assert(frame && index < SCENE_MAX_NODES);
    const scene_node_t *nodes = frame->nodes;
    uint32_t id = nodes[index].texture.id;
    uint32_t mixed = id * DRAW_HASH;
    size_t slot = (size_t)(((uint64_t)mixed * DRAW_SLOTS) >> DRAW_NAME_BITS);
    /* At most one entry per node. At least half the slots remain empty. */
    for (size_t i = 0; i < DRAW_SLOTS && frame->owners[slot]; ++i) {
        uint32_t first = frame->owners[slot] - 1u;
        if (nodes[first].texture.id == id)
            return first;
        slot = (slot + 1) % DRAW_SLOTS;
    }
    assert(!frame->owners[slot]);
    frame->owners[slot] = (uint32_t)(index + 1);
    return (uint32_t)index;
}

static float draw_radius(const scene_node_t *node, const draw_skin_t *skin)
{
    assert(node != NULL);
    const scene_detail_t *detail = node->detail;
    if (detail && !scene_has_valid_lod_range(detail))
        return -1;
    float extent = 0;
    if (detail && detail->repeat.count) {
        extent = scene_repeat_extent(&detail->repeat);
        if (extent < 0 || node->material.blend == SCENE_BLENDED)
            return -1;
    }
    float radius = node->mesh.radius_m;
    if (detail && detail->cache)
        radius = fmaxf(radius, detail->radius_m);
    size_t levels = detail && !detail->cache ? detail->count : 0;
    assert(levels < SCENE_MAX_LODS);
    for (size_t i = 0; i < levels; ++i) {
        radius = fmaxf(radius, detail->levels[i].mesh.radius_m);
    }
    if (skin)
        radius = anim_compute_radius(radius, skin->matrices, skin->count);
    return extent > 0 && !isfinite(radius + extent) ? -1 : radius + extent;
}

static bool draw_select_mesh(draw_history_t *history, mesh_t *mesh, const scene_node_t *node,
                             draw_bounds_t bounds)
{
    assert(history && mesh);
    assert(node != NULL);
    const scene_detail_t *detail = node->detail;
    if (detail && detail->max_distance_m > 0 &&
        draw_is_distant(bounds.centre, detail->max_distance_m))
        return false;
    if (!detail || (detail->count == 0 && detail->min_radius_px == 0)) {
        history->generation = 0;
        return true;
    }
    float scale = draw_scale(bounds.model);
    float radius = bounds.radius_m * scale;
    float pixels = draw_radius_px(bounds.centre, radius, bounds.focal_px);
    if (pixels < detail->min_radius_px)
        return false;
    size_t previous = draw_previous_level(history, node);
    float projected = detail->cache ? draw_pixels_per_m(bounds, scale) : pixels;
    size_t level = draw_level(detail, previous, projected);
    history->requested = level;
    if (detail->cache) {
        /* The regular drawable remains live even with a zero budget. Never submit a
         * candidate outside the common bound used for culling and error projection. */
        for (; level < detail->count; ++level) {
            mesh_t candidate = mesh_cache_get(detail->cache, detail->levels[level].slot);
            if (mesh_is_live(candidate) && candidate.radius_m <= detail->radius_m) {
                *mesh = candidate;
                break;
            }
        }
    } else if (level) {
        *mesh = detail->levels[level - 1].mesh;
    }
    history->level = level;
    return true;
}

static float draw_pixels_per_m(draw_bounds_t bounds, float scale)
{
    if (scale == 0)
        return 0;
    double radius = (double)bounds.radius_m * scale;
    double near_m = -(double)bounds.centre.z - radius;
    if (near_m <= 0)
        return INFINITY;
    /* Perspective magnifies transverse error by f/z. Depth errors can also move
     * the image radially, by at most f * radial / z^2 per metre. */
    double radial = hypot(bounds.centre.x, bounds.centre.y) + radius;
    return (float)(scale * (double)bounds.focal_px / near_m * hypot(1, radial / near_m));
}

static bool draw_is_distant(vec3_t centre, float limit_m)
{
    assert(limit_m > 0);
    double x = centre.x;
    double y = centre.y;
    double z = centre.z;
    return x * x + y * y + z * z > (double)limit_m * limit_m;
}

static float draw_scale(mat4_t world)
{
    /* Row sums of the Gram matrix bound shear from scaled ancestors. */
    vec3_t x = mat_right(world);
    vec3_t y = mat_up_axis(world);
    vec3_t z = mat_forward(world);
    float xy = fabsf(vec_dot(x, y));
    float xz = fabsf(vec_dot(x, z));
    float yz = fabsf(vec_dot(y, z));
    float bound = fmaxf(vec_dot(x, x) + xy + xz, vec_dot(y, y) + xy + yz);
    return sqrtf(fmaxf(bound, vec_dot(z, z) + xz + yz));
}

static size_t draw_previous_level(draw_history_t *history, const scene_node_t *node)
{
    assert(history && node);
    const scene_detail_t *detail = node->detail;
    assert(detail && detail->count < SCENE_MAX_LODS);
    bool known = history->generation == node->generation && history->base_vao == node->mesh.vao &&
                 history->finest == detail->finest &&
                 history->screen_error == (detail->cache != NULL);
    for (size_t i = 0; i < SCENE_MAX_LODS - 1; ++i) {
        float threshold = i < detail->count ? draw_threshold(detail, i) : 0;
        if (threshold != history->below_px[i]) {
            known = false;
        }
        history->below_px[i] = threshold;
    }
    history->generation = node->generation;
    history->base_vao = node->mesh.vao;
    history->finest = detail->finest;
    history->screen_error = detail->cache != NULL;
    return known ? history->requested : SCENE_MAX_LODS;
}

static void draw_insert(draw_queue_t *queue, draw_entry_t entry)
{
    assert(queue && queue->count < SCENE_MAX_NODES);
    size_t at = draw_upper_bound(queue, entry.key);
    draw_entry_t *slot = &queue->entries[at];
    assert(at <= queue->count);
    if (at < queue->count) {
        memmove(slot + 1, slot, (queue->count - at) * sizeof(*slot));
    }
    *slot = entry;
    queue->count++;
}

static size_t draw_upper_bound(const draw_queue_t *queue, draw_key_t key)
{
    assert(queue && queue->count < SCENE_MAX_NODES);
    size_t high = queue->count;
    if (high == 0 || !draw_is_before(key, queue->entries[high - 1].key))
        return high;
    size_t low = 0;
    high--;
    while (low < high) {
        size_t middle = low + ((high - low) >> 1);
        if (draw_is_before(key, queue->entries[middle].key)) {
            high = middle;
        } else {
            low = middle + 1;
        }
    }
    return low;
}

static bool draw_is_before(draw_key_t a, draw_key_t b)
{
    bool blend = (a.layer_program & DRAW_BLEND) != 0;
    if (blend != ((b.layer_program & DRAW_BLEND) != 0))
        return !blend;
    /* Stable insertion keeps equal-depth blends in scene order, regardless of GL names. */
    if (blend)
        return a.depth_m > b.depth_m;
    if (a.layer_program != b.layer_program)
        return a.layer_program < b.layer_program;
    if (a.texture_order != b.texture_order)
        return a.texture_order < b.texture_order;
    if (a.texture_mesh != b.texture_mesh)
        return a.texture_mesh < b.texture_mesh;
    return a.depth_m < b.depth_m;
}
