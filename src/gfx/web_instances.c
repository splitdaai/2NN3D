/* Optional Wasm host for an opaque instance batch. The fallback uses render_instances_draw. */

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/web_instances.h"
#include "render_instances.h"

enum {
    WEB_GL = 1,
    WEB_GPU = 2,
    WEB_MAX_INSTANCES = 262144,
    WEB_MESH_WORDS = 4,
    WEB_VERTEX_FLOATS = 12,
    WEB_RECORD_FLOATS = 8,
    WEB_UNIFORM_FLOATS = 28
};

typedef struct {
    renderer_t renderer;
    render_batch_t batch;
    instance_t *items;
    instance_cell_t *cells;
} web_gl_t;

struct web_instances {
    web_gl_t *gl;
    size_t count;
    float radius;
};

typedef struct {
    web_instances_view_t view;
    float radius;
} web_uniforms_t;

_Static_assert(sizeof(mesh_cpu_t) == WEB_MESH_WORDS * sizeof(uint32_t), "wasm32 mesh descriptor");
_Static_assert(sizeof(mesh_vertex_t) == WEB_VERTEX_FLOATS * sizeof(float), "vertex stride");
_Static_assert(sizeof(instance_t) == WEB_RECORD_FLOATS * sizeof(float), "instance stride");
_Static_assert(sizeof(web_uniforms_t) == WEB_UNIFORM_FLOATS * sizeof(float), "uniform stride");

/* The selected browser device, or zero before setup and after a reported device failure. */
extern int web_device_mode(void);

/* Copy a triangle mesh and records into a new set of device buffers. */
extern bool web_gpu_upload(web_instances_t *owner, const mesh_cpu_t *mesh,
                           const instance_t *items, size_t count);

/* Replace a validated contiguous range on the device. */
extern bool web_gpu_update(web_instances_t *owner, size_t first, const instance_t *items,
                           size_t count);

/* Encode one compute and indirect raster pass on the attached canvas. */
extern bool web_gpu_draw(web_instances_t *owner, const web_uniforms_t *uniforms);

/* Drop all buffers for one batch. Safe after a failed upload. */
extern void web_gpu_release(web_instances_t *owner);

/* Check all three components before a GPU upload. */
static bool web_finite(vec3_t value);

/* Check index bounds and finite positions and normals for the triangle list. */
static bool web_mesh_valid(const mesh_cpu_t *mesh);

/* Validate records before replacing any part of a live batch. */
static bool web_items_valid(const instance_t *items, size_t count, float radius);

/* Allocate the fallback buffers and compile the engine shader with a current GL context. */
static bool web_gl_init(web_instances_t *owner, const mesh_cpu_t *mesh, const instance_t *items);

/* Copy changed records and rebuild only their matching visibility bounds. */
static void web_gl_update(web_gl_t *gl, size_t first, const instance_t *items, size_t count);

/* Submit the original unmodified engine instance shader to the current framebuffer. */
static bool web_gl_draw(web_gl_t *gl, const web_instances_view_t *view);

web_instances_t *web_instances_create(const mesh_cpu_t *mesh, const instance_t *items,
                                      size_t count)
{
    int mode = web_device_mode();
    if ((mode != WEB_GPU && mode != WEB_GL) || !web_mesh_valid(mesh) || !count ||
        count > WEB_MAX_INSTANCES)
        return NULL;
    float radius = mesh_radius(mesh);
    if (!isfinite(radius) || !web_items_valid(items, count, radius))
        return NULL;
    web_instances_t *owner = calloc(1, sizeof(*owner));
    if (!owner)
        return NULL;
    owner->count = count;
    owner->radius = radius;
    bool ready = mode == WEB_GPU ? web_gpu_upload(owner, mesh, items, count) :
                                   web_gl_init(owner, mesh, items);
    if (!ready) {
        web_instances_destroy(owner);
        return NULL;
    }
    return owner;
}

bool web_instances_update(web_instances_t *batch, size_t first, const instance_t *items,
                          size_t count)
{
    if (!batch || first >= batch->count || !count || count > batch->count - first ||
        !web_items_valid(items, count, batch->radius) || !web_device_mode())
        return false;
    if (!batch->gl)
        return web_gpu_update(batch, first, items, count);
    web_gl_update(batch->gl, first, items, count);
    return true;
}

bool web_instances_draw(web_instances_t *batch, const web_instances_view_t *view)
{
    if (!batch || !view || !web_finite(view->clear) || !web_finite(view->light_dir) ||
        !web_finite(view->sun_color) || !isfinite(view->ambient) || view->ambient < 0 ||
        !isfinite(view->sun_intensity) || view->sun_intensity < 0 ||
        !web_finite(vec_scale(view->sun_color, view->sun_intensity)) || !web_device_mode())
        return false;
    for (size_t i = 0; i < MAT_FLOATS; i++)
        if (!isfinite(view->view_proj.m[i]))
            return false;
    if (batch->gl)
        return web_gl_draw(batch->gl, view);
    web_uniforms_t uniforms = {.view = *view, .radius = batch->radius};
    return web_gpu_draw(batch, &uniforms);
}

void web_instances_destroy(web_instances_t *batch)
{
    if (!batch)
        return;
    web_gl_t *gl = batch->gl;
    if (gl) {
        render_instances_deinit(&gl->renderer.instances);
        texture_deinit(&gl->batch.texture);
        mesh_deinit(&gl->batch.mesh);
        free(gl->items);
        free(gl->cells);
        free(gl);
    } else {
        web_gpu_release(batch);
    }
    free(batch);
}

static bool web_finite(vec3_t value)
{
    return isfinite(value.x) && isfinite(value.y) && isfinite(value.z);
}

static bool web_mesh_valid(const mesh_cpu_t *mesh)
{
    if (!mesh || !mesh->vertices || !mesh->indices || !mesh->vertex_count ||
        !mesh->index_count || mesh->index_count % MESH_TRIANGLE_CORNERS ||
        mesh->vertex_count > PTRDIFF_MAX / sizeof(*mesh->vertices) ||
        mesh->index_count > PTRDIFF_MAX / sizeof(*mesh->indices))
        return false;
    for (size_t i = 0; i < mesh->index_count; ++i)
        if (mesh->indices[i] >= mesh->vertex_count)
            return false;
    for (size_t i = 0; i < mesh->vertex_count; ++i) {
        const mesh_vertex_t *v = mesh->vertices + i;
        vec3_t normal = vec_make(v->nx, v->ny, v->nz);
        if (!web_finite(vec_make(v->px, v->py, v->pz)) || !web_finite(normal) ||
            !(vec_dot(normal, normal) > 0) || !isfinite(vec_dot(normal, normal)))
            return false;
    }
    return true;
}

static bool web_items_valid(const instance_t *items, size_t count, float radius)
{
    if (!items)
        return false;
    for (size_t i = 0; i < count; ++i) {
        const instance_t *item = items + i;
        if (!web_finite(item->position) || !web_finite(item->tint) || !isfinite(item->yaw_rad) ||
            !(item->scale > 0) || !isfinite(item->scale * radius))
            return false;
    }
    return true;
}

static bool web_gl_init(web_instances_t *owner, const mesh_cpu_t *mesh, const instance_t *items)
{
    assert(owner && owner->count && mesh && items);
    web_gl_t *gl = calloc(1, sizeof(*gl));
    if (!gl)
        return false;
    owner->gl = gl;
    gl->items = malloc(owner->count * sizeof(*gl->items));
    gl->cells = malloc(owner->count * sizeof(*gl->cells));
    render_batch_t *batch = &gl->batch;
    const uint8_t white[TEXTURE_CHANNELS] = {255, 255, 255, 255};
    texture_rgba8_t image = {white, sizeof(white), 1, 1};
    if (!gl->items || !gl->cells || mesh_upload(&batch->mesh, mesh) != MESH_OK ||
        texture_upload_rgba(&batch->texture, image, TEXTURE_SRGB) != TEXTURE_OK ||
        render_instances_init(&gl->renderer.instances) != RENDER_OK)
        return false;
    batch->instances = gl->items;
    batch->cells = gl->cells;
    batch->count = owner->count;
    batch->cell_count = owner->count;
    batch->material.tint = vec_make(1, 1, 1);
    web_gl_update(gl, 0, items, owner->count);
    return render_device_is_ok();
}

static void web_gl_update(web_gl_t *gl, size_t first, const instance_t *items, size_t count)
{
    assert(gl && items && count);
    memcpy(gl->items + first, items, count * sizeof(*items));
    for (size_t i = 0; i < count; ++i) {
        gl->cells[first + i] = (instance_cell_t){
            .first = first + i, .count = 1,
            .centre = items[i].position, .max_scale = items[i].scale
        };
    }
}

static bool web_gl_draw(web_gl_t *gl, const web_instances_view_t *view)
{
    assert(gl && view);
    appearance_t appearance = appearance_default();
    appearance.lighting.light_props = false;
    render_pass_t pass = {
        .appearance = &appearance, .batches = &gl->batch, .batch_count = 1,
        .env = {.ambient = view->ambient, .light_dir = view->light_dir,
                .sun_color = view->sun_color, .sun_intensity = view->sun_intensity}
    };
    render_day_view_t day = {0};
    glEnable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glClearColor(view->clear.x, view->clear.y, view->clear.z, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    gl->renderer.stats = (perf_render_t){0};
    render_instances_draw(&gl->renderer, &pass, view->view_proj, &day);
    return true;
}
