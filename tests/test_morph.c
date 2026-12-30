/* Exercise animated weights across the cgltf ownership boundary and expanded corners. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/gltf_import.h"
#include "test.h"

enum { MORPH_CORNERS = 3, MORPH_TARGETS = 2 };
static const char MORPH_TRIANGLE[] = NN3D_TEST_ROOT "/fuzz/corpus/gltf/morph.gltf";

/* Check independently timed LINEAR and STEP tracks, including a negative loop time. */
static void test_morph_play(const gltf_asset_t *asset);

/* Verify defaults, cross-fade geometry, flat normals and reuse of the original base. */
static void test_morph_shape(const gltf_asset_t *asset);

/* Reject invalid public inputs before publishing a pose. */
static void test_morph_errors(const gltf_asset_t *asset);

/* Exercise failed reads with decoded source data in place. */
static void test_morph_document(void);

/* Mutate the loaded document to test its layout and numeric boundaries. */
static void test_morph_invalid(cgltf_data *data);

/* Decode into an empty temporary asset and free it on every result. */
static gltf_status_t test_morph_decode(const cgltf_data *data, size_t bytes);

void test_morph_run(void)
{
    gltf_asset_t *asset = NULL;
    gltf_status_t status = gltf_asset_create(&asset, MORPH_TRIANGLE);
    if (!test_check(status == GLTF_OK, "import animated shape"))
        return;
    gltf_info_t info = gltf_asset_info(asset);
    test_check(info.morph_targets == MORPH_TARGETS && info.morph_clips == 2 &&
               !info.clips && !gltf_asset_clip(asset, 0), "weight clips are separate from bones");
    test_morph_play(asset);
    test_morph_shape(asset);
    test_morph_errors(asset);
    gltf_asset_destroy(asset);
    test_morph_document();
}

static void test_morph_play(const gltf_asset_t *asset)
{
    assert(asset);
    gltf_morph_pose_t pose = {0};
    gltf_morph_cursor_t cursor = {.time_s = -0.5, .loop = true};
    test_check(gltf_morph_sample(asset, &pose, cursor) == GLTF_OK &&
               pose.weights[0] == 0.5f && pose.weights[1] == 0, "wrap before zero");
    cursor.time_s = 2;
    test_check(gltf_morph_sample(asset, &pose, cursor) == GLTF_OK &&
               pose.weights[1] == 1, "last key wraps to first");
    cursor.loop = false;
    cursor.time_s = 5;
    test_check(gltf_morph_sample(asset, &pose, cursor) == GLTF_OK &&
               pose.weights[0] == 0 && pose.weights[1] == 0, "hold clamped last key");
    cursor.clip = 1;
    cursor.time_s = 0.99;
    test_check(gltf_morph_sample(asset, &pose, cursor) == GLTF_OK &&
               pose.weights[1] == 0, "hold STEP until boundary");
    cursor.time_s = 1;
    test_check(gltf_morph_sample(asset, &pose, cursor) == GLTF_OK &&
               pose.weights[1] == 1, "STEP takes effect at the key");
}

static void test_morph_shape(const gltf_asset_t *asset)
{
    assert(asset);
    const gltf_mesh_t *mesh = gltf_asset_mesh(asset, 0);
    if (!test_check(mesh && mesh->per_corner && mesh->cpu.vertex_count == MORPH_CORNERS,
                    "expanded morph corners"))
        return;
    const mesh_vertex_t *initial = mesh->cpu.vertices;
    test_check(initial[0].pz == 0.5f && initial[2].px == 2, "node overrides mesh defaults");
    gltf_morph_cursor_t rest = {.clip = NN_NONE};
    gltf_morph_cursor_t linear = {.time_s = 0.5};
    gltf_morph_cursor_t step = {.clip = 1, .time_s = 1};
    gltf_morph_pose_t from = {0};
    gltf_morph_pose_t to = {0};
    mesh_vertex_t output[MORPH_CORNERS] = {0};
    test_check(gltf_morph_sample(asset, &from, linear) == GLTF_OK &&
               gltf_morph_sample(asset, &to, step) == GLTF_OK &&
               gltf_morph_blend(&from, &from, &to, 0.5f) == GLTF_OK &&
               gltf_morph_deform(asset, output, MORPH_CORNERS, &from) == GLTF_OK,
               "sample both clips and crossfade in place");
    test_check(output[0].pz == 0.5f && output[2].px == 2.5f, "deltas follow source indices");
    vec3_t normal = vec_make(output[0].nx, output[0].ny, output[0].nz);
    test_check(test_near_vec(normal, vec_normalize(vec_make(0, -0.5f, 1))),
               "normal follows deformed face");
    test_check(gltf_morph_sample(asset, &from, rest) == GLTF_OK &&
               gltf_morph_deform(asset, output, MORPH_CORNERS, &from) == GLTF_OK &&
               output[2].px == 2 && initial[2].px == 2, "rest pose does not accumulate drift");
}

static void test_morph_errors(const gltf_asset_t *asset)
{
    assert(asset);
    gltf_morph_pose_t pose = {.count = MORPH_TARGETS, .weights = {0, -0.5f}};
    gltf_morph_cursor_t invalid = {.time_s = NAN};
    mesh_vertex_t out[MORPH_CORNERS] = {0};
    test_check(gltf_morph_sample(asset, &pose, invalid) == GLTF_ERR_ARG &&
               gltf_morph_blend(&pose, &pose, &pose, INFINITY) == GLTF_ERR_ARG &&
               pose.weights[1] == -0.5f, "invalid inputs leave the previous pose intact");
    test_check(gltf_morph_deform(asset, out, 1, &pose) == GLTF_ERR_CAPACITY,
               "undersized morph scratch");
    test_check(gltf_morph_deform(asset, out, MORPH_CORNERS, &pose) == GLTF_ERR_FORMAT,
               "reject collapsed triangle");
    pose.weights[1] = FLT_MAX;
    test_check(gltf_morph_deform(asset, out, MORPH_CORNERS, &pose) == GLTF_ERR_FORMAT,
               "reject overflowing positions");
    pose.weights[1] = NAN;
    test_check(gltf_morph_deform(asset, out, MORPH_CORNERS, &pose) == GLTF_ERR_ARG,
               "reject nonfinite weights");
}

static void test_morph_document(void)
{
    cgltf_options options = {0};
    cgltf_data *data = NULL;
    cgltf_result result = cgltf_parse_file(&options, MORPH_TRIANGLE, &data);
    if (!test_check(result == cgltf_result_success, "parse weight fixture"))
        return;
    if (test_check(gltf_validate(data) == GLTF_OK &&
                   cgltf_load_buffers(&options, data, MORPH_TRIANGLE) == cgltf_result_success,
                   "load morph buffers"))
        test_morph_invalid(data);
    cgltf_free(data);
}

static void test_morph_invalid(cgltf_data *data)
{
    assert(data && data->animations_count);
    size_t base = MORPH_CORNERS * (sizeof(mesh_vertex_t) + sizeof(uint32_t));
    test_check(test_morph_decode(data, base) == GLTF_ERR_LIMIT,
               "expanded targets share the geometry budget");
    cgltf_animation *animation = data->animations;
    cgltf_animation_sampler *sampler = animation->samplers;
    sampler->interpolation = cgltf_interpolation_type_cubic_spline;
    test_check(test_morph_decode(data, GLTF_MAX_BYTES) == GLTF_ERR_UNSUPPORTED,
               "unsupported weight interpolation");
    sampler->interpolation = cgltf_interpolation_type_linear;
    cgltf_accessor *output = sampler->output;
    --output->count;
    test_check(test_morph_decode(data, GLTF_MAX_BYTES) == GLTF_ERR_FORMAT,
               "each key has exactly one value per target");
    ++output->count;
    cgltf_mesh *mesh = data->meshes;
    cgltf_primitive *part = mesh->primitives;
    cgltf_morph_target *target = part->targets;
    cgltf_attribute *attr = target->attributes;
    attr->type = cgltf_attribute_type_normal;
    test_check(test_morph_decode(data, GLTF_MAX_BYTES) == GLTF_ERR_FORMAT,
               "normal target requires an authored normal");
    attr->type = cgltf_attribute_type_position;
    cgltf_accessor *input = sampler->input;
    cgltf_buffer_view *view = input->buffer_view;
    uint8_t *bytes = view->buffer->data;
    uint8_t *keys = bytes + view->offset + input->offset;
    memcpy(keys + input->stride, keys, sizeof(float));
    test_check(test_morph_decode(data, GLTF_MAX_BYTES) == GLTF_ERR_FORMAT,
               "reject repeated weight times");
}

static gltf_status_t test_morph_decode(const cgltf_data *data, size_t bytes)
{
    assert(data);
    gltf_asset_t *asset = calloc(1, sizeof(*asset));
    if (!asset)
        return GLTF_ERR_ALLOC;
    gltf_status_t status = gltf_read_meshes(asset, data, bytes);
    gltf_asset_destroy(asset);
    return status;
}
