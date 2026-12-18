/* Exercises replay recording, file boundaries and simulation hash coverage without a window. */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "nn3d/path.h"
#include "nn3d/replay.h"
#include "test.h"

enum { TEST_REPLAY_ACTIONS = 2, TEST_REPLAY_CAPACITY = 2 };
static const replay_config_t TEST_CONFIG = { .step_s = 0.125f, .actions = TEST_REPLAY_ACTIONS };

/* Independently encoded one-tick v1 file, including negative zero in the second axis. */
static const uint8_t TEST_FILE[] = {
    'N','N','R','P', 1,0,0,0, 0,0,0,0x3e, 2,0,0,0, 1,0,0,0,
    2,0,0,0, 0,0,0x80,0x3e, 0,0,0,0xbf, 0,0,0x80,0x3f, 0,0,0,0x80
};

/* Replace one byte, then present exactly size bytes to each reader. */
typedef struct {
    size_t offset;
    uint8_t byte;
    size_t size;
    replay_status_t expected;
} replay_damage_t;

static const replay_damage_t TEST_DAMAGE[] = {
    { 0, 'X', sizeof(TEST_FILE), REPLAY_ERR_FORMAT }, /* magic */
    { 4, 2, sizeof(TEST_FILE), REPLAY_ERR_FORMAT },   /* version */
    { 8, 1, sizeof(TEST_FILE), REPLAY_ERR_FORMAT },   /* dt bits */
    { 12, 3, sizeof(TEST_FILE), REPLAY_ERR_FORMAT },  /* action count */
    { 16, 3, sizeof(TEST_FILE), REPLAY_ERR_CAPACITY },
    { 16, 2, sizeof(TEST_FILE), REPLAY_ERR_FORMAT },  /* missing second row */
    { 16, 0, sizeof(TEST_FILE), REPLAY_ERR_FORMAT },  /* extra row */
    { 20, 4, sizeof(TEST_FILE), REPLAY_ERR_FORMAT },  /* unknown action bit */
    { 27, 0x7f, sizeof(TEST_FILE), REPLAY_ERR_FORMAT }, /* infinite yaw */
    { 35, 0xff, sizeof(TEST_FILE), REPLAY_ERR_FORMAT }, /* infinite axis */
    { 0, 'N', 3, REPLAY_ERR_FORMAT }, { 0, 'N', sizeof(TEST_FILE) - 1, REPLAY_ERR_FORMAT },
    { 0, 'N', sizeof(TEST_FILE) + 1, REPLAY_ERR_FORMAT }
};

/* Round-trips real input across a zero-step frame and a two-step frame. */
static void test_replay_input(const char *path);

/* Verify remapping after ordinary playback has set the original action slots. */
static void test_replay_mapping(const replay_t *replay, input_t *playback);

/* Verifies that the file writer produced the expected little-endian bytes. */
static bool test_replay_bytes(const char *path);

/* Rejects incompatible headers, invalid records, short files and trailing bytes. */
static void test_replay_files(const char *path);

/* Writes exactly size bytes for a file-format test. */
static bool test_replay_write(const char *path, const uint8_t *bytes, size_t size);

/* Exercises the highest action bit and confirms failed records preserve the latch. */
static void test_replay_actions(void);

/* Verifies authoritative transform selection, holes and stale body references. */
static void test_replay_hash(void);

/* A body-only hash must track the active manual pose without a scene update. */
static void test_replay_manual_body(void);

/* Checks reference lifetime, slot ordering and mandatory body coverage in a selection. */
static void test_replay_selection(void);

void test_replay_run(const char *dir)
{
    test_replay_selection();
    char path[PATH_BYTES];
    if (!test_check(test_path(path, dir, "replay-test.nnrp"), "replay scratch path"))
        return;
    test_replay_input(path);
    test_replay_files(path);
    test_replay_actions();
    test_replay_hash();
    test_replay_manual_body();
}

static void test_replay_input(const char *path)
{
    input_axis_bind_t axis = { .action = 0, .positive = INPUT_KEY_W, .source = INPUT_SOURCE_KEYS };
    input_edge_bind_t edge = { .action = 1, .key = INPUT_KEY_SPACE };
    input_map_t map = { .axes = &axis, .axis_count = 1, .edges = &edge, .edge_count = 1 };
    input_t source = {0};
    input_t playback = {0};
    replay_step_t storage[TEST_REPLAY_CAPACITY];
    replay_t replay = {0};
    replay_look_t look = { .yaw_rad = 0.25f, .pitch_rad = -0.5f };
    test_check(input_init(&source, map) == INPUT_OK &&
               replay_init(&replay, storage, TEST_REPLAY_CAPACITY, TEST_CONFIG) == REPLAY_OK,
               "initialize capture");
    input_feed_key(&source, INPUT_KEY_SPACE, true);
    test_check(replay_latch(&replay, &source) == REPLAY_OK, "latch on zero-step frame");
    input_end_frame(&source);
    input_feed_key(&source, INPUT_KEY_W, true);
    test_check(replay_latch(&replay, &source) == REPLAY_OK &&
               replay_record(&replay, &source, look) == REPLAY_OK, "record first step");
    /* Scripted axes may carry any finite binary32 value, including signed zero. */
    replay.steps[0].axes[1] = -0.0f;
    test_check(replay_save(&replay, path) == REPLAY_OK && test_replay_bytes(path),
               "writer matches independent v1 bytes");
    test_check(replay_load(&replay, path) == REPLAY_OK && replay.count == 1, "read one step");
    look = (replay_look_t){0};
    input_script_press(&playback, INPUT_MAX_ACTIONS - 1, true);
    test_check(replay_apply(&replay, &playback, &look, 0) == REPLAY_OK &&
               input_axis(&playback, 0) == 1 && signbit(input_axis(&playback, 1)) &&
               input_is_pressed(&playback, 1) && !input_is_pressed(&playback, INPUT_MAX_ACTIONS - 1)
               && look.yaw_rad == 0.25f && look.pitch_rad == -0.5f, "recorded input and look");
    test_replay_mapping(&replay, &playback);
    test_check(replay_record(&replay, &source, look) == REPLAY_OK &&
               replay_apply(&replay, &playback, &look, 1) == REPLAY_OK &&
               !input_is_pressed(&playback, 1), "second step consumes no second edge");
    test_check(replay_record(&replay, &source, look) == REPLAY_ERR_CAPACITY &&
               replay_apply(&replay, &playback, &look, replay.count) == REPLAY_ERR_ARG,
               "recording and playback bounds");
}

static void test_replay_mapping(const replay_t *replay, input_t *playback)
{
    const uint32_t mapping[] = {5, INPUT_MAX_ACTIONS - 1};
    const uint32_t duplicate[] = {5, 5};
    const uint32_t invalid[] = {5, INPUT_MAX_ACTIONS};
    const replay_map_t bad[] = {
        { .actions = duplicate, .count = 2 },
        { .actions = invalid, .count = 2 },
        { .actions = mapping, .count = 1 },
        { .actions = NULL, .count = 2 }
    };
    replay_look_t look = {0};
    replay_output_t out = { .input = playback, .look = &look };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        test_check(replay_apply_mapped(replay, out, 0, bad[i]) == REPLAY_ERR_ARG &&
                   look.yaw_rad == 0 && look.pitch_rad == 0 && input_axis(playback, 0) == 1 &&
                   input_is_pressed(playback, 1), "bad maps preserve both outputs");
    }
    replay_map_t map = { .actions = mapping, .count = 2 };
    test_check(replay_apply_mapped(replay, out, 0, map) == REPLAY_OK &&
               input_axis(playback, 5) == 1 && input_is_pressed(playback, INPUT_MAX_ACTIONS - 1) &&
               input_axis(playback, 0) == 0 && !input_is_pressed(playback, 1) &&
               look.yaw_rad == 0.25f && look.pitch_rad == -0.5f,
               "mapped axes and presses replace stale actions and preserve look");
}

static bool test_replay_bytes(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL)
        return false;
    uint8_t bytes[sizeof(TEST_FILE) + 1];
    size_t count = fread(bytes, 1, sizeof(bytes), file);
    bool closed = fclose(file) == 0;
    return closed && count == sizeof(TEST_FILE) && memcmp(bytes, TEST_FILE, count) == 0;
}

static void test_replay_files(const char *path)
{
    replay_t replay = {0};
    replay_step_t storage[TEST_REPLAY_CAPACITY];
    test_check(replay_init(&replay, storage, TEST_REPLAY_CAPACITY, TEST_CONFIG) == REPLAY_OK,
               "reader initialized");
    for (size_t i = 0; i < sizeof(TEST_DAMAGE) / sizeof(TEST_DAMAGE[0]); i++) {
        replay_damage_t item = TEST_DAMAGE[i];
        uint8_t bytes[sizeof(TEST_FILE) + 1] = {0};
        memcpy(bytes, TEST_FILE, sizeof(TEST_FILE));
        bytes[item.offset] = item.byte;
        replay.count = 1;
        replay.pending_presses = 1;
        test_check(replay_load_buffer(&replay, bytes, item.size) == item.expected &&
                   replay.count == 0 && replay.pending_presses == 0, "reject malformed buffer");
        replay.count = 1;
        replay.pending_presses = 1;
        test_check(test_replay_write(path, bytes, item.size) &&
                   replay_load(&replay, path) == item.expected && replay.count == 0 &&
                   replay.pending_presses == 0, "reject malformed file without playable prefix");
    }
    test_check(replay_load_buffer(&replay, TEST_FILE, sizeof(TEST_FILE)) == REPLAY_OK &&
               replay.count == 1 && replay.steps[0].look.yaw_rad == 0.25f &&
               signbit(replay.steps[0].axes[1]), "decode exact binary32 values from memory");
    test_check(replay_load_buffer(&replay, NULL, 0) == REPLAY_ERR_FORMAT && replay.count == 0,
               "empty replay buffer is a truncated header");
    test_check(replay_save(&replay, path) == REPLAY_OK && replay_load(&replay, path) == REPLAY_OK &&
               replay.count == 0, "empty file round trip");
}

static bool test_replay_write(const char *path, const uint8_t *bytes, size_t size)
{
    FILE *file = fopen(path, "wb");
    if (file == NULL)
        return false;
    size_t written = fwrite(bytes, 1, size, file);
    bool closed = fclose(file) == 0;
    return closed && written == size;
}

static void test_replay_actions(void)
{
    replay_t replay = {0};
    replay_step_t step = {0};
    replay_config_t config = { .step_s = 1, .actions = INPUT_MAX_ACTIONS };
    input_t input = {0};
    test_check(replay_init(&replay, &step, 1, config) == REPLAY_OK, "all actions supported");
    input_script_enable(&input, true);
    input_script_press(&input, INPUT_MAX_ACTIONS - 1, true);
    test_check(replay_latch(&replay, &input) == REPLAY_OK, "latch highest action");
    input_script_axis(&input, 0, NAN);
    replay_look_t look = {0};
    test_check(replay_record(&replay, &input, look) == REPLAY_ERR_ARG && replay.count == 0,
               "invalid sample does not consume input");
    input_script_axis(&input, 0, 0);
    test_check(replay_record(&replay, &input, look) == REPLAY_OK && replay.pending_presses == 0 &&
               replay_apply(&replay, &input, &look, 0) == REPLAY_OK &&
               input_is_pressed(&input, INPUT_MAX_ACTIONS - 1), "retain and consume last action");
}

static void test_replay_hash(void)
{
    static scene_t scene;
    physics_world_t world = {0};
    uint64_t base = 0;
    uint64_t hash = 0;
    size_t hole = 0;
    size_t root = 0;
    size_t body = 0;
    test_check(scene_init(&scene) == SCENE_OK && physics_init(&world, &scene) == PHYSICS_OK &&
               replay_hash(&world, &base) == REPLAY_OK && base == UINT64_C(14695981039346656037),
               "empty FNV offset");
    test_check(replay_hash_float(base, 1.0f) == UINT64_C(5436486313599315864),
               "game fields extend the scene hash in little-endian order");
    test_check(test_add_root(&scene, &hole, vec_zero()) && test_add_root(&scene, &root, vec_zero())
               && scene_remove(&scene, hole) == SCENE_OK &&
               physics_add(&world, &body, (physics_desc_t){ .node = root }) == PHYSICS_OK &&
               replay_hash(&world, &base) == REPLAY_OK, "world with a vacant slot");
    scene.nodes[hole].position.x = 5;
    scene.nodes[root].previous.position.x = 7;
    test_check(replay_hash(&world, &hash) == REPLAY_OK && hash == base, "skip holes and history");
    test_check(physics_set_velocity(&world, body, vec_make(-0.0f, 0, 0)) == PHYSICS_OK &&
               replay_hash(&world, &hash) == REPLAY_OK && hash != base, "raw float sign bit");
    base = hash;
    world.bodies[body].on_ground = true;
    test_check(replay_hash(&world, &hash) == REPLAY_OK && hash != base, "ground flag affects hash");
    mat4_t manual = mat_identity();
    test_check(scene_set_local(&scene, root, manual) == SCENE_OK &&
               replay_hash(&world, &base) == REPLAY_OK, "manual matrix");
    manual.m[0] = 2;
    test_check(scene_set_local(&scene, root, manual) == SCENE_OK &&
               replay_hash(&world, &hash) == REPLAY_OK && hash != base, "manual matrix bits");
    base = hash;
    test_check(scene_remove(&scene, root) == SCENE_OK && replay_hash(&world, &hash) ==
               REPLAY_ERR_SCENE && hash == base, "stale body leaves hash unchanged");
}

static void test_replay_manual_body(void)
{
    scene_t scene = {0};
    physics_world_t world = {0};
    size_t node = NN_NONE;
    size_t body = NN_NONE;
    bool built = physics_init(&world, &scene) == PHYSICS_OK
              && test_add_root(&scene, &node, vec_zero())
              && physics_add(&world, &body, (physics_desc_t){ .node = node }) == PHYSICS_OK;
    if (!test_check(built, "manual replay body"))
        return;
    uint64_t before = 0;
    uint64_t after = 0;
    test_check(scene_set_local(&scene, node, mat_identity()) == SCENE_OK &&
               replay_hash_nodes(&world, &before, NULL, 0) == REPLAY_OK &&
               scene_set_local(&scene, node, mat_translate(vec_up())) == SCENE_OK &&
               replay_hash_nodes(&world, &after, NULL, 0) == REPLAY_OK && before != after,
               "body-only hash follows manual translation");
}

static void test_replay_selection(void)
{
    static scene_t scene;
    physics_world_t world = {0};
    size_t root = 0;
    size_t child = 0;
    size_t body = 0;
    nn_ref_t nodes[3] = {0};
    if (!test_check(scene_init(&scene) == SCENE_OK && physics_init(&world, &scene) == PHYSICS_OK &&
                    test_add_root(&scene, &root, vec_up()) &&
                    scene_add(&scene, &child, root) == SCENE_OK, "node selection scene"))
        return;
    physics_desc_t desc = { .node = root };
    if (!test_check(physics_add(&world, &body, desc) == PHYSICS_OK &&
                    scene_capture_ref(&scene, &nodes[0], child) == SCENE_OK &&
                    scene_capture_ref(&scene, &nodes[1], root) == SCENE_OK, "node selection setup"))
        return;
    nodes[2] = nodes[0];
    uint64_t all = 0;
    uint64_t hash = 0;
    test_check(replay_hash(&world, &all) == REPLAY_OK &&
               replay_hash_nodes(&world, &hash, nodes, 3) == REPLAY_OK && hash == all,
               "out-of-order and duplicate references match full hash");
    test_check(scene_set_scale(&scene, child, vec_make(2, 1, 1)) == SCENE_OK &&
               replay_hash_nodes(&world, &hash, nodes, 3) == REPLAY_OK && hash != all,
               "selected non-body transform affects hash");
    uint64_t bodies = 0;
    test_check(replay_hash_nodes(&world, &bodies, NULL, 0) == REPLAY_OK &&
               physics_set_velocity(&world, body, vec_up()) == PHYSICS_OK &&
               replay_hash_nodes(&world, &hash, NULL, 0) == REPLAY_OK && hash != bodies,
               "empty selection still hashes body state");
    uint64_t previous = hash;
    test_check(scene_remove(&scene, child) == SCENE_OK &&
               scene_add(&scene, &child, root) == SCENE_OK &&
               replay_hash_nodes(&world, &hash, nodes, 3) == REPLAY_ERR_SCENE &&
               hash == previous, "reused slot cannot silently change selection");
    test_check(replay_hash_nodes(&world, &hash, NULL, 1) == REPLAY_ERR_ARG && hash == previous &&
               replay_hash_nodes(&world, &hash, nodes, SCENE_MAX_NODES + 1) == REPLAY_ERR_ARG &&
               hash == previous, "invalid selection leaves hash unchanged");
}
