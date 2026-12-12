/* Render-free seat and reset check. Read the two selected poses without adding a game API. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "convoy.c"

enum { WARMUP = 120, DRIVE = 40, DRAIN = 30 };
static const float STEP_S = 1.0f / 60.0f;
static const float ALPHA = 0.5f;
static const float EPSILON = 0.0001f;

typedef struct {
    demo_t demo;
    scene_t scene;
    scene_t view;
    physics_world_t physics;
    camera_t camera;
    control_t control;
    input_t input;
    convoy_t *room;
    size_t failures;
} probe_t;

/* Stop on a fixture error. Pose mismatches are reported separately. */
static void require(bool ok, const char *operation);
/* Initialize a fresh room from the checkout's authored course. */
static void setup(probe_t *p, const char *assets);
/* Apply one frame as the game does. A zero-step frame still consumes its input. */
static void frame(probe_t *p, bool step);
/* Return the current world position or fail the fixture. */
static vec3_t position(const scene_t *scene, size_t node);
/* Project the room's planar position onto the authored terrain. */
static vec3_t ground(const probe_t *p, vec3_t point);
/* Report a world-space position or unit direction error. */
static void compare(probe_t *p, const char *label, vec3_t actual, vec3_t expected);
/* Check the newly selected predicted pose and delayed remote on a frame without a step. */
static void swap(probe_t *p);
/* Verify that a held reset is latched once and appears at the selected seat's spawn. */
static void reset(probe_t *p);
/* Confirm ordinary fixed movement still blends between distinct endpoints. */
static void ordinary(probe_t *p);
/* Cover startup, both directions, reset, a free camera and a fresh room. */
static size_t run(const char *assets);

int main(int argc, char **argv)
{
    require(argc == 2, "pass the Rover assets directory");
    size_t failures = run(argv[1]);
    failures += run(argv[1]);
    printf("Presentation failures: %zu\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}

static void require(bool ok, const char *operation)
{
    if (!ok) {
        fprintf(stderr, "Fixture failed: %s\n", operation);
        exit(EXIT_FAILURE);
    }
}

static void setup(probe_t *p, const char *assets)
{
    require(scene_init(&p->scene) == SCENE_OK, "scene");
    require(physics_init(&p->physics, &p->scene) == PHYSICS_OK, "physics");
    demo_host_t host = {
        .scene = &p->scene, .physics = &p->physics, .input = &p->input,
        .control = &p->control, .camera = &p->camera, .asset_root = assets
    };
    require(demo_init(&p->demo, host) == DEMO_OK, "load course");
    require(convoy_create(&p->room, &p->demo, STEP_S) == ROVER_OK, "create room");
}

static void frame(probe_t *p, bool step)
{
    uint64_t tick = p->room->server.tick;
    convoy_latch(p->room, &p->input);
    require(demo_begin_frame(&p->demo) == DEMO_OK, "input");
    if (step) {
        require(scene_snapshot(&p->scene) == SCENE_OK, "snapshot");
        require(convoy_step(p->room) == ROVER_OK, "step");
    }
    require(p->room->server.tick == tick + (uint64_t)step, "fixed clock");
    require(demo_finish_frame(&p->demo, STEP_S * ALPHA) == DEMO_OK, "camera");
    require(scene_interpolate(&p->scene, &p->view, ALPHA) == SCENE_OK, "interpolate");
    camera_obstacles_t limits = {.world = &p->physics, .terrain = &p->demo.terrain};
    require(camera_clamp_chase(&p->camera, &p->view, limits) == CAMERA_OK, "clearance");
    input_end_frame(&p->input);
}

static vec3_t position(const scene_t *scene, size_t node)
{
    vec3_t point = {0};
    require(scene_world_position(scene, &point, node) == SCENE_OK, "world position");
    return point;
}

static vec3_t ground(const probe_t *p, vec3_t point)
{
    float height = 0;
    terrain_status_t status = terrain_surface_height(&p->demo.terrain, &height, point.x, point.z);
    require(status == TERRAIN_OK, "surface height");
    point.y = height + p->physics.bodies[p->demo.player.body].radius_m;
    return point;
}

static void compare(probe_t *p, const char *label, vec3_t actual, vec3_t expected)
{
    float error = vec_length(vec_sub(actual, expected));
    printf("%s error %.8g\n", label, (double)error);
    if (!isfinite(error) || error > EPSILON)
        ++p->failures;
}

static void swap(probe_t *p)
{
    const convoy_t *room = p->room;
    size_t next = 1 - room->active;
    const convoy_driver_t *driver = &room->drivers[next];
    replica_pose_t other = {0};
    replica_status_t result = replica_sample(&driver->remote, &other, CONVOY_PLAYBACK,
                                              driver->clock.estimate);
    require(result == REPLICA_OK, "remote pose");
    size_t camera = p->demo.camera_node;
    vec3_t eye = position(&p->view, camera);
    input_feed_key(&p->input, INPUT_KEY_TAB, true);
    frame(p, false);
    input_feed_key(&p->input, INPUT_KEY_TAB, false);
    require(room->active == next, "selected driver");

    size_t car = p->demo.player.node;
    vec3_t target = ground(p, driver->local.position);
    mat4_t rotation = quat_matrix(driver->local.rotation);
    compare(p, "local", position(&p->view, car), target);
    compare(p, "heading", mat_forward(p->view.nodes[car].world), mat_forward(rotation));
    compare(p, "remote", position(&p->view, room->ghost), ground(p, other.position));
    compare(p, "remote heading", mat_forward(p->view.nodes[room->ghost].world),
            mat_forward(quat_matrix(other.rotation)));
    if (p->demo.chase) {
        vec3_t arm = mat_translation(p->view.nodes[camera].local);
        eye = vec_add(target, mat_mul_dir(rotation, arm));
    }
    compare(p, "camera", position(&p->view, camera), eye);
}

static void reset(probe_t *p)
{
    const convoy_driver_t *driver = &p->room->drivers[p->room->active];
    vec3_t spawn = ground(p, driver->motion.spawn);
    input_feed_key(&p->input, INPUT_KEY_R, true);
    frame(p, false);
    compare(p, "reset before step", position(&p->view, p->demo.player.node), spawn);
    frame(p, true);
    require(driver->local.teleport, "latched reset");
    compare(p, "reset on step", position(&p->view, p->demo.player.node), spawn);
    frame(p, true);
    require(!driver->local.teleport, "held reset");
    input_feed_key(&p->input, INPUT_KEY_R, false);
    for (size_t i = 0; i < DRAIN; ++i)
        frame(p, true);
}

static void ordinary(probe_t *p)
{
    size_t car = p->demo.player.node;
    input_feed_key(&p->input, INPUT_KEY_W, true);
    for (size_t i = 0; i < DRIVE; ++i)
        frame(p, true);
    vec3_t a = position(&p->scene, car);
    frame(p, true);
    vec3_t b = position(&p->scene, car);
    require(vec_length(vec_sub(a, b)) > EPSILON, "ordinary displacement");
    compare(p, "ordinary", position(&p->view, car), vec_scale(vec_add(a, b), ALPHA));
    input_feed_key(&p->input, INPUT_KEY_W, false);
}

static size_t run(const char *assets)
{
    probe_t *p = calloc(1, sizeof(*p));
    require(p != NULL, "allocate");
    setup(p, assets);
    vec3_t original = p->demo.player.spawn;
    input_feed_key(&p->input, INPUT_KEY_TAB, true);
    frame(p, false);
    require(p->room->active == 0, "no swap before joining");
    input_feed_key(&p->input, INPUT_KEY_TAB, false);
    for (size_t i = 0; i < WARMUP; ++i)
        frame(p, true);
    require(convoy_is_live(p->room), "join");
    ordinary(p);
    swap(p);
    reset(p);
    ordinary(p);
    swap(p);
    input_feed_key(&p->input, INPUT_KEY_C, true);
    frame(p, false);
    input_feed_key(&p->input, INPUT_KEY_C, false);
    require(!p->demo.chase, "detach");
    swap(p);
    convoy_destroy(p->room);
    compare(p, "release spawn", p->demo.player.spawn, original);
    demo_deinit(&p->demo);
    size_t failures = p->failures;
    free(p);
    return failures;
}
