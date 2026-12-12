#include "nn3d/asset.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %d %s\n", __LINE__, #c);                                         \
            return 1;                                                                              \
        }                                                                                          \
        checks++;                                                                                  \
    } while (0)
static unsigned checks;
static scene_t s, backup;
static pipe_instance_t instances[20736], copy[20736];
static pipe_cell_t cells[36];
static asset_pose_t p[PIPE_JOINTS], q[PIPE_JOINTS], mix[PIPE_JOINTS];
static mat4_t bones[PIPE_JOINTS];

/* Check scene selection, skin remapping, matrix parents and rigid descendants. */
static int check_mixed(asset_t *a);
/* Test the authored full turn at fractional, wrapped and reversed playhead times. */
static int check_motion(asset_t *a);

static int check_mixed(asset_t *a)
{
    CHECK(a->node_count == 6 && a->part_count == 5 && a->clips == 1);
    CHECK(a->order[0] == 1 && a->order[1] == 3 && a->order[4] == 2);
    CHECK(a->joint[1] && a->joint[3]);
    for (size_t i = 0; i < a->node_count; i++)
        CHECK(a->parents[i] == NN_NONE || a->parents[i] < i);
    CHECK(asset_palette(a, 0, bones) == 2);
    mat4_t identity = mat_identity();
    for (size_t i = 0; i < 2; i++)
        for (size_t j = 0; j < 16; j++)
            CHECK(fabsf(bones[i].m[j] - identity.m[j]) < 1e-6f);
    CHECK(asset_palette(a, 1, bones) == 0);
    for (size_t i = 1; i <= 3; i++) {
        const asset_part_t *part = a->parts + i;
        CHECK(part->node == 4 && part->mesh.index_count == 3);
        for (size_t k = 0; k < 3; k++)
            CHECK(part->mesh.indices[k] == k);
        CHECK(vec_near(part->color, vec_make(.4f, .6f, .8f), 1e-6f));
        CHECK(part->surface.blend == PIPE_BLEND && part->surface.opacity == .75f);
        CHECK(part->surface.metallic == .2f && part->surface.roughness == .8f);
        CHECK(part->surface.emission.x == .5f);
    }
    CHECK(asset_sample(a, 0, .5f, false, p));
    asset_update(a, p);
    CHECK(p[4].scale.x == 2 && p[4].scale.y == 2 && p[4].scale.z == 2);
    CHECK(asset_palette(a, 0, bones) == 2);
    CHECK(vec_near(mat_translation(bones[0]), vec_make(1, 1, -2), 1e-5f));
    CHECK(vec_near(mat_translation(a->world[4]), vec_make(2, 1, -3), 1e-6f));

    /* Attachment always uses rest transforms, including the two skipped joints. */
    size_t parent, slots[SCENE_MAX_NODES], needed;
    scene_init(&s);
    CHECK(!scene_add(&s, &parent, NN_NONE));
    CHECK(!scene_set_position(&s, parent, vec_make(10, 0, 0)));
    CHECK(!asset_attach(a, &s, parent, slots, &needed));
    CHECK(needed == 9 && s.count == 10);
    CHECK(vec_near(mat_translation(s.nodes[slots[0]].world), vec_make(10, 0, 0), 1e-6f));
    CHECK(vec_near(mat_translation(s.nodes[slots[4]].world), vec_make(10, 2, 4), 1e-6f));
    CHECK(s.nodes[s.nodes[slots[4]].parent].parent == parent);
    size_t child = s.nodes[slots[1]].parent, ancestor = s.nodes[child].parent;
    CHECK(s.nodes[ancestor].parent == parent && ancestor < child && child < slots[1]);
    for (size_t i = 1; i <= 3; i++) {
        CHECK(s.nodes[slots[i]].parent == child);
        mat4_t world = s.nodes[slots[i]].world;
        CHECK(vec_near(mat_translation(world), vec_make(12, 1, -3), 1e-6f));
        CHECK(vec_near(mat_forward(world), vec_make(0, 0, -1), 1e-6f));
        CHECK(vec_near(mat_mul_point(world, vec_make(0, 0, 1)), vec_make(12, 1, -2), 1e-6f));
    }
    CHECK(!scene_set_local(&s, ancestor, mat_translate(vec_make(5, 0, 0))));
    scene_update(&s);
    CHECK(vec_near(mat_translation(s.nodes[slots[2]].world), vec_make(15, 1, -3), 1e-6f));
    CHECK(vec_near(mat_translation(s.nodes[slots[4]].world), vec_make(10, 2, 4), 1e-6f));
    return 0;
}

static int check_motion(asset_t *a)
{
    const float pi = 3.14159265359f;
    vec3_t delta;
    CHECK(asset_duration(a, 0) == 1);
    CHECK(asset_sample(a, 0, .0625f, false, p));
    CHECK(fabsf(quat_euler(p[1].rot).y - pi / 6) < 1e-5f);
    CHECK(asset_sample(a, 0, 0, false, p) && asset_sample(a, 0, .25f, false, q));
    asset_mix(mix, p, q, a->node_count, .25f);
    CHECK(fabsf(quat_euler(mix[1].rot).y - pi / 6) < 1e-5f);
    CHECK(asset_sample_motion(a, 0, 1, 0, 1, true, p, &delta));
    CHECK(vec_near(delta, vec_make(2, 2 * pi, -4), 1e-5f));
    CHECK(vec_near(p[1].pos, vec_make(0, 1, 0), 1e-6f));
    CHECK(asset_sample_motion(a, 0, 1, .75f, 1.25f, true, p, &delta));
    CHECK(vec_near(delta, vec_make(1, pi, -2), 1e-5f));
    CHECK(vec_near(p[1].pos, vec_make(0, 1.5f, 0), 1e-6f));
    CHECK(fabsf(quat_euler(p[1].rot).y) < 1e-6f);
    CHECK(asset_sample_motion(a, 0, 1, 1.25f, -.25f, true, p, &delta));
    CHECK(vec_near(delta, vec_make(-3, -3 * pi, 6), 1e-5f));
    CHECK(asset_sample_motion(a, 0, 1, -2, 3, false, p, &delta));
    CHECK(vec_near(delta, vec_make(2, 2 * pi, -4), 1e-5f));
    CHECK(asset_sample_motion(a, 0, 1, .25f, .25f, true, p, &delta));
    CHECK(vec_near(delta, vec_zero(), 1e-6f));
    CHECK(!asset_sample_motion(a, 0, 1, NAN, 1, true, p, &delta));
    CHECK(!asset_sample_motion(a, 0, 1, 0, INFINITY, true, p, &delta));
    CHECK(!asset_sample_motion(a, 0, 2, 0, 1, true, p, &delta));
    CHECK(!asset_sample_motion(a, 0, a->node_count, 0, 1, true, p, &delta));
    CHECK(!asset_sample_motion(a, 1, 1, 0, 1, true, p, &delta));
    vec3_t sum = vec_zero();
    for (int i = 0; i < 60; i++) {
        float t0 = (float)i / 60, t1 = (float)(i + 1) / 60;
        CHECK(asset_sample_motion(a, 0, 1, t0, t1, true, p, &delta));
        CHECK(p[1].pos.x == 0 && p[1].pos.z == 0 && fabsf(quat_euler(p[1].rot).y) < 1e-6f);
        sum = vec_add(sum, delta);
        CHECK(fabsf(asset_fade(t0, 1) + asset_fade(1 - t0, 1) - 1) < 1e-6f);
    }
    CHECK(vec_near(sum, vec_make(2, 2 * pi, -4), 2e-5f));
    return 0;
}

int main(void)
{
    pipe_key_t keys[] = {{0, 2, 3, 3, true},
                         {1, 2, 1, 2, false},
                         {2, 1, 1, 1, false},
                         {3, 1, 2, 9, true},
                         {4, 2, 1, 1, false}};
    pipe_sort(keys, 5);
    CHECK(keys[0].slot == 2 && keys[1].slot == 4 && keys[2].slot == 1 && keys[3].slot == 3 &&
          keys[4].slot == 0);
    pipe_item_t lod = {.count = 2, .threshold = {100}};
    CHECK(pipe_lod(&lod, 94) == 1);
    CHECK(pipe_lod(&lod, 102) == 1);
    CHECK(pipe_lod(&lod, 106) == 0);
    CHECK(isinf(pipe_pixels(2, 1, 500)));
    CHECK(!pipe_visible(mat_identity(), vec_zero(), vec_make(0, 0, .9f), .1f, .5f));
    for (int i = 0; i < 256; i++) {
        float x = (float)i / 255;
        CHECK(fabsf(pipe_srgb(pipe_linear(x)) - x) < 1e-6f);
    }
    terrain_t t = {0};
    CHECK(!terrain_init_flat(&t, 33, 1, 0));
    pipe_scatter_t cfg = {31, 144, 24, 24, .04f, -1, 1, .9f, 1, NULL, 0, 0};
    size_t n = 0, ng = 0;
    CHECK(pipe_scatter(&t, cfg, instances, 20736, cells, 36, &n, &ng));
    CHECK(n == 20736 && ng == 36);
    CHECK(pipe_scatter(&t, cfg, copy, 20736, cells, 36, &n, &ng));
    CHECK(!memcmp(copy, instances, sizeof(copy)));
    CHECK(!pipe_scatter(&t, cfg, copy, 20735, cells, 36, &n, &ng));
    vec3_t zero = vec_zero();
    cfg.exclusions = &zero;
    cfg.exclusion_count = 1;
    cfg.exclusion_radius = 3;
    CHECK(pipe_scatter(&t, cfg, copy, 20736, cells, 36, &n, &ng));
    CHECK(n < 20736);
    for (size_t k = 0; k < n; k++)
        CHECK(vec_length(copy[k].position) >= 3);
    terrain_deinit(&t);
    asset_t *a = NULL;
    size_t slots[SCENE_MAX_NODES], needed = 0;
    CHECK(asset_create(&a, "overflow.gltf") != ASSET_OK);
    CHECK(asset_create(&a, "missing.gltf") != ASSET_OK);
    CHECK(asset_create(&a, "cycle.gltf") != ASSET_OK);
    CHECK(asset_create(&a, "bad-times.gltf") == ASSET_INVALID);
    CHECK(asset_create(&a, "bad-rotation.gltf") == ASSET_INVALID);
    CHECK(!asset_create(&a, "first-scene.gltf"));
    CHECK(a->node_count == 1 && a->part_count == 0 && mat_translation(a->world[0]).x == 9);
    asset_destroy(a);
    a = NULL;
    CHECK(!asset_create(&a, "nonunit.gltf"));
    CHECK(a->node_count == 3 && a->part_count == 1);
    for (size_t i = 0; i < 3; i++) {
        pipe_vec4_t w = a->parts[0].extra[i].weight;
        CHECK(w.x == .25f && w.y == .75f && w.z == 0 && w.w == 0);
    }
    asset_destroy(a);
    a = NULL;
    CHECK(!asset_create(&a, "mixed.gltf"));
    CHECK(!check_mixed(a));
    CHECK(!check_motion(a));
    asset_destroy(a);
    a = NULL;
    CHECK(!asset_create(&a, "external.gltf"));
    asset_destroy(a);
    a = NULL;
    CHECK(!asset_create(&a, "small.gltf"));
    CHECK(a->node_count == 2 && a->part_count == 1 && a->parts[0].mesh.vertex_count == 3);
    scene_init(&s);
    CHECK(!asset_attach(a, &s, NN_NONE, slots, &needed));
    CHECK(needed == 3);
    CHECK(vec_near(mat_translation(s.nodes[slots[0]].world), vec_make(2, 1, -3), 1e-6f));
    while (s.count < SCENE_MAX_NODES) {
        size_t id;
        CHECK(!scene_add(&s, &id, NN_NONE));
    }
    backup = s;
    CHECK(asset_attach(a, &s, NN_NONE, slots, &needed) == ASSET_CAPACITY);
    CHECK(needed == 3 && !memcmp(&backup, &s, sizeof(s)));
    for (size_t i = 3; i < 6; i++)
        CHECK(!scene_remove(&s, i));
    backup = s;
    CHECK(asset_attach(a, &s, s.count - 1, slots, &needed) == ASSET_CAPACITY);
    CHECK(needed == 3 && !memcmp(&backup, &s, sizeof(s)));
    CHECK(!asset_attach(a, &s, NN_NONE, slots, &needed));
    CHECK(needed == 3 && slots[0] == 5 && s.count == SCENE_MAX_NODES);
    asset_destroy(a);
    a = NULL;
    CHECK(!asset_create(&a, "Signal.glb"));
    CHECK(a->node_count == 1 && a->part_count == 1 && a->parts[0].mesh.vertex_count == 1176 &&
          a->parts[0].maps[0].w == 128 && a->parts[0].surface.metallic == .25f);
    asset_destroy(a);
    a = NULL;

    CHECK(!asset_create(&a, "joint.gltf"));
    CHECK(asset_palette(a, 0, bones) == 1);
    mat4_t identity = mat_identity();
    for (size_t i = 0; i < 16; i++)
        CHECK(fabsf(bones[0].m[i] - identity.m[i]) < 1e-6f);
    CHECK(asset_sample(a, 0, 0, false, p) && p[1].pos.x == 0);
    CHECK(asset_sample(a, 0, .5f, false, q) && q[1].pos.x == 1);
    CHECK(asset_extract(p[1], q + 1).x == 1 && q[1].pos.x == 0);
    CHECK(asset_sample(a, 0, 1, false, q) && q[1].pos.x == 2);
    CHECK(asset_sample(a, 1, .5f, false, q) && q[1].pos.x == 0);
    vec3_t delta;
    CHECK(asset_sample_motion(a, 1, 1, .75f, 1.25f, true, q, &delta));
    CHECK(delta.x == 2 && q[1].pos.x == 0);
    CHECK(asset_sample_motion(a, 0, 1, .75f, 2.25f, true, q, &delta));
    CHECK(delta.x == 3 && q[1].pos.x == 0);
    asset_destroy(a);
    a = NULL;
    memset(p, 0, sizeof(p));
    memset(q, 0, sizeof(q));
    CHECK(!asset_create(&a, "RiggedSimple.glb"));
    CHECK(a->node_count == 5 && a->part_count == 1 && a->clips == 1 &&
          a->parts[0].mesh.vertex_count == 160);
    CHECK(asset_palette(a, 0, bones) == 2);
    /* The sample's inverse binds both encode a quarter turn in mesh space. */
    mat4_t quarter_turn = mat_rotate_z(1.5707963268f);
    for (size_t i = 0; i < 2; i++)
        for (size_t k = 0; k < 16; k++)
            CHECK(fabsf(bones[i].m[k] - quarter_turn.m[k]) < .0001f);
    CHECK(asset_sample(a, 0, 0, false, p));
    CHECK(asset_sample(a, 0, asset_duration(a, 0), true, q));
    CHECK(!memcmp(p, q, sizeof(p)));
    mat4_t rest = bones[1];
    CHECK(asset_sample(a, 0, .9f, false, q));
    asset_mix(mix, p, q, a->node_count, 0);
    CHECK(!memcmp(mix, p, a->node_count * sizeof(*p)));
    asset_mix(mix, p, q, a->node_count, 1);
    CHECK(!memcmp(mix, q, a->node_count * sizeof(*q)));
    asset_update(a, q);
    CHECK(asset_palette(a, 0, bones) == 2);
    CHECK(vec_length(vec_sub(mat_mul_point(bones[1], vec_make(0, 0, 4)),
                             mat_mul_point(rest, vec_make(0, 0, 4)))) > .01f);
    p[0].rot = quat_from_euler(vec_make(0, 6.10865238f, 0));
    q[0].rot = quat_from_euler(vec_make(0, .17453293f, 0));
    asset_mix(mix, p, q, 1, asset_fade(.5f, 1));
    CHECK(fabsf(mix[0].rot.w) > .99999f);
    asset_destroy(a);
    printf("PASS %u checks including the per-instance exclusion sweep\n", checks);
    return 0;
}
