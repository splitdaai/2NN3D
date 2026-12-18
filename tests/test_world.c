/* Check strict versioned manifests and atomic placement of static glTF models. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/world.h"
#include "test.h"

static const char WORLD_FIXTURE[] = NN3D_TEST_ROOT "/assets/gltf/block.glb";
static const char WORLD_RIG[] = NN3D_TEST_ROOT "/assets/gltf/rig.gltf";
static const char WORLD_VALID[] =
    "{\"objects\":[{\"position\":[1e1,-0.25,1e-1],\"model\":\"dir/a.gltf\"},"
    "{\"rotation\":[0,2,0,2],\"model\":\"block.glb\",\"position\":[0,0,4],"
    "\"scale\":[2,3,4]}],\"version\":1}";

typedef struct {
    const gltf_asset_t *block;
    const gltf_asset_t *rig;
} world_test_assets_t;

typedef struct {
    const char *json;
    world_status_t status;
    size_t object;
} world_test_case_t;

typedef struct {
    scene_t *scene;
    scene_t *saved;
    world_assets_t assets;
} world_test_scene_t;

static const world_test_case_t WORLD_INVALID[] = {
    {.json = "{\"objects\":[]}",
     .status = WORLD_ERR_FIELD, .object = SIZE_MAX},
    {.json = "{\"version\":1}",
     .status = WORLD_ERR_FIELD, .object = SIZE_MAX},
    {.json = "{\"version\":2,\"objects\":[]}",
     .status = WORLD_ERR_VERSION, .object = SIZE_MAX},
    {.json = "{\"version\":10,\"objects\":[]}",
     .status = WORLD_ERR_VERSION, .object = SIZE_MAX},
    {.json = "{\"version\":1.0,\"objects\":[]}",
     .status = WORLD_ERR_VERSION, .object = SIZE_MAX},
    {.json = "{\"version\":1.00000001,\"objects\":[]}",
     .status = WORLD_ERR_VERSION, .object = SIZE_MAX},
    {.json = "{\"version\":1,\"version\":1,\"objects\":[]}",
     .status = WORLD_ERR_FIELD, .object = SIZE_MAX},
    {.json = "{\"objects\":[],\"objects\":false,\"version\":1}",
     .status = WORLD_ERR_FIELD, .object = SIZE_MAX},
    {.json = "{\"version\":1,\"objects\":[]}{}",
     .status = WORLD_ERR_JSON, .object = SIZE_MAX},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"../a.glb\"}]}",
     .status = WORLD_ERR_PATH, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"/a.glb\"}]}",
     .status = WORLD_ERR_PATH, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a//b.glb\"}]}",
     .status = WORLD_ERR_PATH, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.txt\"}]}",
     .status = WORLD_ERR_PATH, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a\"}]}",
     .status = WORLD_ERR_PATH, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a:b.glb\"}]}",
     .status = WORLD_ERR_PATH, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a\\\\b.glb\"}]}",
     .status = WORLD_ERR_PATH, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\"}]}",
     .status = WORLD_ERR_FIELD, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[0,0,0],"
     "\"unknown\":[1,1,1]}]}",
     .status = WORLD_ERR_FIELD, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[0,0,0],"
     "\"model\":\"b.glb\"}]}",
     .status = WORLD_ERR_FIELD, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[1,2]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[1e999,2,3]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"position\":[1e39,2,3]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[01,2,3]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[1.,2,3]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[1e,2,3]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[0,0,0],"
     "\"rotation\":[0,0,0,0]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[0,0,0],"
     "\"scale\":[0,1,1]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[0,0,0],"
     "\"scale\":[1,1,0]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[0,0,0],"
     "\"scale\":[1,0,1]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[0,0,0],"
     "\"scale\":[-1,1,1]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[0,0,0],"
     "\"scale\":[1,-1,1]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[0,0,0],"
     "\"scale\":[1,1,-1]}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[],\"extra\":1}",
     .status = WORLD_ERR_FIELD, .object = SIZE_MAX},
    {.json = "{\"version\":1,\"version\":2,\"objects\":[]}",
     .status = WORLD_ERR_FIELD, .object = SIZE_MAX},
    {.json = "{\"version\":1,\"objects\":[{\"position\":[0,0,0]}]}",
     .status = WORLD_ERR_FIELD, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[1,2,3}]}",
     .status = WORLD_ERR_TRANSFORM, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"mo\\del\":\"a.glb\",\"position\":[0,0,0]}]}",
     .status = WORLD_ERR_JSON, .object = 0},
    {.json = "{\"version\":1,\"objects\":[{\"mo\x01" "del\":\"a.glb\",\"position\":[0,0,0]}]}",
     .status = WORLD_ERR_JSON, .object = 0},
};

/* Compare rejected documents against the retained valid placements. */
static void world_check_invalid(world_t *world);
/* Verify that a line break resets the byte column, including at end of input. */
static void world_check_location(world_t *world);
/* Exercise the length limit for a single numeric token. */
static void world_check_number_limit(world_t *world, const world_t *saved);
/* Include the array and byte limits without embedding long repeated literals. */
static void world_check_limits(world_t *world, const world_t *saved);
/* Check the parser stops at the exact first byte that exceeds the path buffer. */
static void world_check_path_limit(world_t *world, const world_t *saved);
/* Verify a diagnostic and check the entire output is unchanged. */
static void world_check_document(world_t *world, const world_t *saved, world_test_case_t test,
                                 size_t size);
/* Exercise model reuse, final transforms and scene rollback. */
static void world_check_placement(world_t *world);
/* Reject missing, invalid or animated models and oversized hand-built worlds. */
static void world_check_resolver(world_test_scene_t test, world_t *candidate);
/* Reject hand-built objects with invalid position, scale or rotation. */
static void world_check_transforms(world_test_scene_t test, world_t *candidate,
                                   const world_t *world);
/* Check independent model instances and their final transforms. */
static void world_check_success(world_test_scene_t test, const world_t *world);
/* Fail when either the second placement root or its glTF child has no slot. */
static void world_check_capacity(world_test_scene_t test, const world_t *world, size_t free_slots);
/* Verify a placement error and byte-for-byte preservation of the scene. */
static void world_check_rejected(world_test_scene_t test, const world_t *world,
                                 world_status_t expected, size_t object);
/* Return the borrowed fixture for each recognised key. */
static world_model_t world_test_resolve(void *assets, const char *relative_path);

void test_world_run(void)
{
    world_t *world = calloc(1, sizeof(*world));
    if (!test_check(world != NULL, "world fixture allocation"))
        return;
    world_status_t status = world_read(world, NULL, WORLD_VALID, sizeof(WORLD_VALID) - 1);
    if (test_check(status == WORLD_OK && world->count == 2, "unordered world fields parse")) {
        test_check(test_near_vec(world->objects[0].position, vec_make(10, -0.25f, 0.1f)),
                   "accepts positive and negative exponents");
        test_check(strcmp(world->objects[0].model, "dir/a.gltf") == 0, "accepts nested glTF");
        test_check(test_near_vec(world->objects[0].scale, vec_make(1, 1, 1)), "default scale");
        test_check(test_near(world->objects[1].rotation.w, sqrtf(0.5f)), "normalizes quaternion");
        world_check_invalid(world);
        world_check_placement(world);
    }
    free(world);
}

static void world_check_invalid(world_t *world)
{
    world_t *saved = malloc(sizeof(*saved));
    if (!test_check(saved != NULL, "allocate world rollback copy"))
        return;
    memcpy(saved, world, sizeof(*saved));
    for (size_t i = 0; i < sizeof(WORLD_INVALID) / sizeof(WORLD_INVALID[0]); i++)
        world_check_document(world, saved, WORLD_INVALID[i], strlen(WORLD_INVALID[i].json));
    const char embedded_nul[] = "{\"version\":1,\"objects\":[{\"model\":\"a\0.glb\"}]}";
    world_test_case_t nul = {.json = embedded_nul, .status = WORLD_ERR_PATH, .object = 0};
    world_check_document(world, saved, nul, sizeof(embedded_nul) - 1);
    world_check_location(world);
    world_check_number_limit(world, saved);
    world_check_limits(world, saved);
    world_check_path_limit(world, saved);
    free(saved);
}

static void world_check_location(world_t *world)
{
    const char json[] = "{\r\n  \"version\":1,\n  ";
    world_error_t error = {0};
    world_status_t status = world_read(world, &error, json, sizeof(json) - 1);
    test_check(status == WORLD_ERR_JSON && error.offset == sizeof(json) - 1 &&
               error.line == 3 && error.column == 3, "world diagnostic at end of third line");
    status = world_read(world, &error, "?", 1);
    test_check(status == WORLD_ERR_JSON && error.offset == 0 &&
               error.line == 1 && error.column == 1, "world diagnostic at first byte");
}

static void world_check_number_limit(world_t *world, const world_t *saved)
{
    const char large_number[] =
        "{\"version\":1,\"objects\":[{\"model\":\"a.glb\",\"position\":[1e-"
        "00000000000000000000000000000000000000000000000000"
        "00000000000000000000000000000000000000000000000000"
        "1,2,3]}]}";
    world_test_case_t number = {.json = large_number, .status = WORLD_ERR_TRANSFORM, .object = 0};
    world_check_document(world, saved, number, sizeof(large_number) - 1);
}

static void world_check_limits(world_t *world, const world_t *saved)
{
    const size_t max_bytes = WORLD_JSON_BYTES + 1;
    char *json = malloc(max_bytes);
    if (!test_check(json != NULL, "allocate oversized world input"))
        return;
    const char prefix[] = "{\"version\":1,\"objects\":[";
    const char suffix[] = "]}";
    const char item[] = "{\"model\":\"a.glb\",\"position\":[0,0,0]}";
    const size_t item_bytes = sizeof(item) - 1;
    const size_t needed = sizeof(prefix) - 1 + (SCENE_MAX_NODES + 1) * (item_bytes + 1) +
                          sizeof(suffix);
    memset(json, ' ', max_bytes);
    world_test_case_t size = {.json = json, .status = WORLD_ERR_SIZE, .object = NN_NONE};
    world_check_document(world, saved, size, max_bytes);

    if (test_check(needed <= max_bytes, "object limit fits world byte budget")) {
        size_t used = sizeof(prefix) - 1;
        memcpy(json, prefix, used);
        for (size_t i = 0; i <= SCENE_MAX_NODES; i++) {
            if (i != 0)
                json[used++] = ',';
            memcpy(json + used, item, item_bytes);
            used += item_bytes;
        }
        memcpy(json + used, suffix, sizeof(suffix) - 1);
        world_test_case_t cap = {
            .json = json, .status = WORLD_ERR_CAPACITY, .object = SCENE_MAX_NODES
        };
        world_check_document(world, saved, cap, used + sizeof(suffix) - 1);
    }
    free(json);
}

static void world_check_path_limit(world_t *world, const world_t *saved)
{
    const char prefix[] = "{\"version\":1,\"objects\":[{\"model\":\"";
    const char suffix[] = ".glb\",\"position\":[0,0,0]}]}";
    char json[sizeof(prefix) - 1 + WORLD_PATH_BYTES + sizeof(suffix)] = {0};
    const size_t start = sizeof(prefix) - 1;
    memcpy(json, prefix, start);
    memset(json + start, 'a', WORLD_PATH_BYTES);
    memcpy(json + start + WORLD_PATH_BYTES, suffix, sizeof(suffix));
    world_error_t error = {0};
    world_status_t status = world_read(world, &error, json, sizeof(json) - 1);
    test_check(status == WORLD_ERR_PATH && error.object == 0 &&
               error.offset == start + WORLD_PATH_BYTES - 1, "diagnose the first overlong byte");
    test_check(memcmp(world, saved, sizeof(*world)) == 0, "long path leaves result untouched");
}

static void world_check_document(world_t *world, const world_t *saved, world_test_case_t test,
                                 size_t size)
{
    world_error_t error = {0};
    world_status_t status = world_read(world, &error, test.json, size);
    bool err = status == test.status && error.object == test.object &&
               error.message && error.offset <= size;
    if (!test_check(err, "bounded world diagnostic"))
        fprintf(stderr, "world expected %d, got %d: %.100s\n", test.status, status, test.json);
    test_check(memcmp(world, saved, sizeof(*world)) == 0, "bad world leaves result untouched");
}

static void world_check_placement(world_t *world)
{
    scene_t *scene = malloc(sizeof(*scene));
    scene_t *saved = malloc(sizeof(*saved));
    gltf_asset_t *block = NULL;
    gltf_asset_t *rig = NULL;
    world_t *candidate = malloc(sizeof(*candidate));
    bool allocated = test_check(scene && saved && candidate, "allocate world placement fixtures");
    bool loaded = allocated && gltf_asset_create(&block, WORLD_FIXTURE) == GLTF_OK &&
                  gltf_asset_create(&rig, WORLD_RIG) == GLTF_OK;
    size_t node = NN_NONE;
    if (allocated && test_check(loaded, "load world fixtures") &&
        test_check(scene_init(scene) == SCENE_OK, "initialize world scene") &&
        test_check(scene_add(scene, &node, NN_NONE) == SCENE_OK &&
                   scene_set_position(scene, node, vec_make(3, 2, 1)) == SCENE_OK,
                   "seed a nonempty scene")) {
        world_test_assets_t models = {.block = block, .rig = rig};
        world_test_scene_t test = {
            .scene = scene,
            .saved = saved,
            .assets = {.resolve = world_test_resolve, .user = &models}
        };
        memcpy(saved, scene, sizeof(*saved));
        memcpy(candidate, world, sizeof(*candidate));
        world_check_resolver(test, candidate);
        world_check_transforms(test, candidate, world);
        world_check_success(test, world);
        world_check_capacity(test, world, 3);
        world_check_capacity(test, world, 2);
    }
    gltf_asset_destroy(rig);
    gltf_asset_destroy(block);
    free(candidate);
    free(saved);
    free(scene);
}

static void world_check_resolver(world_test_scene_t test, world_t *candidate)
{
    strcpy(candidate->objects[1].model, "missing.glb");
    world_check_rejected(test, candidate, WORLD_ERR_ASSET, 1);
    strcpy(candidate->objects[1].model, "/absolute.glb");
    world_check_rejected(test, candidate, WORLD_ERR_PATH, 1);
    strcpy(candidate->objects[1].model, "rig.gltf");
    world_check_rejected(test, candidate, WORLD_ERR_ASSET, 1);
    candidate->count = SCENE_MAX_NODES + 1;
    world_check_rejected(test, candidate, WORLD_ERR_CAPACITY, NN_NONE);
}

static void world_check_transforms(world_test_scene_t test, world_t *candidate,
                                   const world_t *world)
{
    memcpy(candidate, world, sizeof(*candidate));
    world_object_t *object = &candidate->objects[1];
    object->position.x = INFINITY;
    world_check_rejected(test, candidate, WORLD_ERR_TRANSFORM, 1);
    object->position = world->objects[1].position;
    object->scale.x = INFINITY;
    world_check_rejected(test, candidate, WORLD_ERR_TRANSFORM, 1);
    const vec3_t invalid_scales[] = {
        {0, 1, 1}, {-1, 1, 1}, {1, 0, 1}, {1, -1, 1}, {1, 1, 0}, {1, 1, -1}
    };
    for (size_t i = 0; i < sizeof(invalid_scales) / sizeof(invalid_scales[0]); i++) {
        object->scale = invalid_scales[i];
        world_check_rejected(test, candidate, WORLD_ERR_TRANSFORM, 1);
    }
    object->scale = world->objects[1].scale;
    object->rotation.w = NAN;
    world_check_rejected(test, candidate, WORLD_ERR_TRANSFORM, 1);
}

static void world_check_success(world_test_scene_t test, const world_t *world)
{
    scene_t *scene = test.scene;
    world_status_t status = world_place(scene, NULL, world, test.assets);
    if (!test_check(status == WORLD_OK && scene->count == 5, "world appends two model instances"))
        return;
    scene_update(scene);
    vec3_t first_position = mat_translation(scene->nodes[2].world);
    test_check(test_near_vec(first_position, vec_make(10, -0.25f, 0.1f)),
               "first model inherits placement position");
    test_check(test_near_vec(mat_translation(scene->nodes[4].world), vec_make(0, 0, 4)) &&
               test_near_vec(scene->nodes[3].scale, vec_make(2, 3, 4)),
               "second model has its own position and scale");
    quat_t rotation = scene->nodes[3].rotation;
    test_check(test_near(rotation.w, sqrtf(0.5f)) &&
               test_near_vec(rotation.imaginary, vec_make(0, sqrtf(0.5f), 0)),
               "second placement preserves normalized non-identity rotation");
}

static void world_check_capacity(world_test_scene_t test, const world_t *world, size_t free_slots)
{
    size_t node = NN_NONE;
    for (size_t i = test.scene->count; i < SCENE_MAX_NODES - free_slots; i++) {
        if (!test_check(scene_add(test.scene, &node, NN_NONE) == SCENE_OK, "fill world test scene"))
            return;
    }
    memcpy(test.saved, test.scene, sizeof(*test.saved));
    world_check_rejected(test, world, WORLD_ERR_CAPACITY, 1);
}

static void world_check_rejected(world_test_scene_t test, const world_t *world,
                                 world_status_t expected, size_t object)
{
    world_error_t error = {0};
    world_status_t status = world_place(test.scene, &error, world, test.assets);
    test_check(error.line == 0 && error.column == 0, "no source location during placement");
    test_check(status == expected && error.object == object && error.message,
               "world placement reports correct failure and object");
    test_check(memcmp(test.scene, test.saved, sizeof(*test.scene)) == 0,
               "world failure preserves existing scene");
}

static world_model_t world_test_resolve(void *user, const char *relative_path)
{
    const world_test_assets_t *assets = user;
    if (strcmp(relative_path, "block.glb") == 0 || strcmp(relative_path, "dir/a.gltf") == 0)
        return (world_model_t){.asset = assets->block};
    if (strcmp(relative_path, "rig.gltf") == 0)
        return (world_model_t){.asset = assets->rig};
    return (world_model_t){0};
}
