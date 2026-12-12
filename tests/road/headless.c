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
    asset_destroy(a);
    a = NULL;
    CHECK(!asset_create(&a, "Signal.glb"));
    CHECK(a->node_count == 1 && a->part_count == 1 && a->parts[0].mesh.vertex_count == 1176 &&
          a->parts[0].maps[0].w == 128 && a->parts[0].surface.metallic == .25f);
    asset_destroy(a);
    a = NULL;

    CHECK(!asset_create(&a, "joint.gltf"));
    CHECK(asset_palette(a, 0, bones) == 1);
    for (size_t i = 0; i < 16; i++)
        CHECK(fabsf(bones[0].m[i] - mat_identity().m[i]) < 1e-6f);
    CHECK(asset_sample(a, 0, 0, false, p) && p[1].pos.x == 0);
    CHECK(asset_sample(a, 0, .5f, false, q) && q[1].pos.x == 1);
    CHECK(asset_extract(p[1], q + 1).x == 1 && q[1].pos.x == 0);
    CHECK(asset_sample(a, 0, 1, false, q) && q[1].pos.x == 2);
    CHECK(asset_sample(a, 1, .5f, false, q) && q[1].pos.x == 0);
    asset_destroy(a);
    a = NULL;
    memset(p, 0, sizeof(p));
    memset(q, 0, sizeof(q));
    CHECK(!asset_create(&a, "RiggedSimple.glb"));
    CHECK(a->node_count == 5 && a->part_count == 1 && a->clips == 1 &&
          a->parts[0].mesh.vertex_count == 160);
    CHECK(asset_palette(a, 0, bones) == 2);
    /* The sample's inverse binds both encode a quarter turn in mesh space. */
    for (size_t i = 0; i < 2; i++)
        for (size_t k = 0; k < 16; k++)
            CHECK(fabsf(bones[i].m[k] - mat_rotate_z(1.5707963268f).m[k]) < .0001f);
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
