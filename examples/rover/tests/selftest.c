/* selftest.c: scripts the rover and checks motion, the camera, and one frame. */

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "convoy.h"
#include "selftest.h"

enum {
    SELFTEST_SEAT_TICKS = 5 * ROVER_SIM_HZ,
    SELFTEST_WHEEL_TICKS = 3,
    SELFTEST_TRUCK_TURN_STEPS = 30,
    SELFTEST_TRUCK_BRAKE_STEPS = 24,
    SELFTEST_TRUCK_WHEELS = 4,
    SELFTEST_STEERING_WHEELS = 2,
    SELFTEST_FORWARD_STEPS = 90,
    SELFTEST_PUSH_STEPS = 120,
    SELFTEST_LIVE_FRAMES = 3,
    SELFTEST_TOP_BLUE = 100,
    SELFTEST_VIEW_SLICE = 8,
    SELFTEST_RGBA = 4,
    SELFTEST_RGB = 3,
    SELFTEST_RED = 0,
    SELFTEST_GREEN = 1,
    SELFTEST_BLUE = 2,
    SELFTEST_PANEL_X = 18,
    SELFTEST_PANEL_Y = 18,
    SELFTEST_STROKE_X = 28,
    SELFTEST_STROKE_Y = 24,
    SELFTEST_PANEL_RED_MAX = 64,
    SELFTEST_STROKE_RED_MIN = 200,
    SELFTEST_CENTER_DIV = 2,
    SELFTEST_QUALITY_WORK_FRAMES = 32,
    SELFTEST_QUALITY_SETTLE_FRAMES = 24
};

static const float SELFTEST_ROLL_DOT_MAX = 0.999f;
static const float SELFTEST_STOP_TRAVEL_M = 0.01f;
static const float SELFTEST_STEER_Z_MIN = 0.1f;
static const float SELFTEST_ROLL_Y_MAX = 0.9f;
static const float SELFTEST_STOP_SPEED_MPS = 0.1f;

static const float SELFTEST_MOVE_M = 1.0f;
static const float SELFTEST_PUSH_M = 0.2f;
static const float SELFTEST_BEHIND_M = 2.0f;
static const float SELFTEST_WINDSOCK_SPAN_M = 0.25f;

/* One frame read back from the device. pixels is owned, RGBA, with a
 * bottom-left origin. */
typedef struct {
    bool grayscale;
    float hud_scale;
    uint8_t *pixels;
    int32_t width_px;
    int32_t height_px;
} selftest_frame_t;

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define SELFTEST_TRY(expr)                          \
    do {                                            \
        selftest_status_t selftest_try_s_ = (expr); \
        if (selftest_try_s_ != SELFTEST_OK)         \
            return selftest_try_s_;                 \
    } while (0)

/* Step a borrowed live room for the requested number of input frames. */
static selftest_status_t selftest_drive_room(rover_t *rover, size_t ticks);

/* Compare a rear wheel's rotation over several ordinary ticks, away from seat switches. */
static selftest_status_t selftest_remote_roll(rover_t *rover);

/* Drives forward and checks the motion and the chase camera. */
static selftest_status_t selftest_forward(rover_t *rover);

/* Use the shipped keys to turn right, check the four local axles and brake. */
static selftest_status_t selftest_truck(rover_t *rover);

#ifdef NN3D_ROVER_SHADOW_REGIONS
/* Draw the borrowed truck after braking. Fail if its cached fixed shadow was not refreshed. */
static selftest_status_t selftest_truck_shadow(rover_t *rover);
#endif

/* Publish a changed grid within one sweep, with warm reflected light at spawn. */
static selftest_status_t selftest_bounce(rover_t *rover, uint64_t previous);

/* Check the turn, wheel rotation and steering after the scripted drive. */
static selftest_status_t selftest_axles(rover_t *rover);

/* Check the parking brake press, hold and release on the shipped key. */
static selftest_status_t selftest_parking_brake(rover_t *rover);

/* Resets, drives into the crate, and checks it moved toward -Z. */
static selftest_status_t selftest_push(rover_t *rover);

/* Check the borrowed rover's rendered frame. An optional borrowed path saves the image.
 * Propagate draw, picture or file failures. */
static selftest_status_t selftest_draw_scene(rover_t *rover, const char *frame_path);

/* Checks the course's F3 binding through the environment submitted by Rover. */
static selftest_status_t selftest_shadow_toggle(rover_t *rover);

/* Admit one optional upload in the borrowed game. Fail if staging or deferral broke. */
static selftest_status_t selftest_warm_detail(rover_t *rover);

/* Draw the preview on demand. Fail if it waits for a second optional grant. */
static selftest_status_t selftest_preview_detail(rover_t *rover);

/* Check that the requested low preset draws fewer casters than high in the same pose. */
static selftest_status_t selftest_low_quality(rover_t *rover);

/* Feed sustained overload for a bounded count without changing the game pose. */
static quality_level_t selftest_quality_overload(quality_t *quality, size_t count);

/* Runs a few wall-clock frames through the same path as play: timestep,
 * draw, swap. Fails with SELFTEST_ERR_RUN when one fails or asks to quit. */
static selftest_status_t selftest_live_frames(rover_t *rover);

/* Runs steps fixed steps with one scripted axis held at 1. */
static selftest_status_t selftest_hold(rover_t *rover, demo_action_t action, size_t steps);

/* Enables the script with every axis and edge released. */
static void selftest_release_all(rover_t *rover);

/* Restores the spawn. Fails with SELFTEST_ERR_RUN. */
static selftest_status_t selftest_reset(rover_t *rover);

/* Checks the visible tip against the mouth on a live rover. Missing nodes fail the check. */
static bool selftest_windsock(const rover_t *rover, vec3_t direction);

/* World position of a node, or the origin when the node is gone. */
static vec3_t selftest_position(const rover_t *rover, size_t node);

/* Prints a labelled vector measurement. */
static void selftest_log(const char *label, vec3_t value);

/* True when the chase camera sits behind and above the player. */
static bool selftest_camera_is_behind(const rover_t *rover);

/* Read the current back buffer. The caller frees out_frame->pixels. */
static selftest_status_t selftest_capture(rover_t *rover, selftest_frame_t *out_frame);

/* Checks the picture and optionally saves it. Acquires nothing. */
static selftest_status_t selftest_judge(const selftest_frame_t *frame, const char *frame_path);

/* Samples the dark panel and first white stroke in logical window units. */
static bool selftest_has_hud(const selftest_frame_t *frame);

/* True when the upper centre pixel is sky blue. */
static bool selftest_has_sky(const selftest_frame_t *frame);

/* True when the lower centre pixel is not sky. */
static bool selftest_has_ground(const selftest_frame_t *frame);

/* Prints a labelled pixel's red, green, and blue. */
static void selftest_log_pixel(const char *label, const uint8_t *px);

/* Points at one RGBA pixel. Origin is bottom-left. */
static const uint8_t *selftest_pixel(const selftest_frame_t *frame, int32_t x, int32_t y);

/* Writes the frame as a top-down binary PPM. Fails with SELFTEST_ERR_FILE. */
static selftest_status_t selftest_write_ppm(const selftest_frame_t *frame, const char *path);

/* Writes every row, top first. False when a write fails. */
static bool selftest_write_rows(const selftest_frame_t *frame, FILE *file);

selftest_status_t selftest_run(rover_t *rover, const char *frame_path)
{
    if (rover == NULL)
        return SELFTEST_ERR_ARG;
    /* Exercise the uploaded mesh and texture handles in a second scene. */
    if (demo_rebuild(&rover->demo) != DEMO_OK)
        return SELFTEST_ERR_RUN;
    if ((rover->indirect.live > 0 || rover->indirect.reflection > 0) &&
        rover_attach_push_proxy(rover, &rover->indirect) != ROVER_OK)
        return SELFTEST_ERR_RUN;
    uint64_t initial = 0;
    if (rover->bounce) {
        SELFTEST_TRY(selftest_bounce(rover, 0));
        initial = indirect_revision(&rover->indirect);
    }
    SELFTEST_TRY(selftest_forward(rover));
    SELFTEST_TRY(selftest_parking_brake(rover));
    SELFTEST_TRY(selftest_push(rover));
    SELFTEST_TRY(selftest_truck(rover));
    if (rover->bounce)
        SELFTEST_TRY(selftest_bounce(rover, initial));
    SELFTEST_TRY(selftest_draw_scene(rover, frame_path));
    return selftest_live_frames(rover);
}

selftest_status_t selftest_convoy(rover_t *rover)
{
    if (!rover || !rover->convoy)
        return SELFTEST_ERR_ARG;
    input_t *input = &rover->input;
    SELFTEST_TRY(selftest_drive_room(rover, SELFTEST_SEAT_TICKS - 2 * ROVER_SIM_HZ));
    input_feed_key(input, INPUT_KEY_W, true);
    input_feed_key(input, INPUT_KEY_D, true);
    SELFTEST_TRY(selftest_drive_room(rover, ROVER_SIM_HZ));
    wheel_motion_t turn = rover->demo.wheels;
    if (turn.distance_m <= 0 || turn.steer_rad >= 0)
        return SELFTEST_ERR_MOTION;
    input_feed_key(input, INPUT_KEY_W, false);
    input_feed_key(input, INPUT_KEY_D, false);
    input_feed_key(input, INPUT_KEY_LSHIFT, true);
    SELFTEST_TRY(selftest_drive_room(rover, ROVER_SIM_HZ - SELFTEST_WHEEL_TICKS));
    float distance = rover->demo.wheels.distance_m;
    SELFTEST_TRY(selftest_remote_roll(rover));
    if (fabsf(rover->demo.wheels.distance_m - distance) > SELFTEST_STOP_TRAVEL_M)
        return SELFTEST_ERR_MOTION;
    input_feed_key(input, INPUT_KEY_LSHIFT, false);
    float spawn = rover->demo.player.spawn.x;
    input_feed_key(input, INPUT_KEY_TAB, true);
    convoy_latch(rover->convoy, input);
    input_feed_key(input, INPUT_KEY_TAB, false);
    if (rover->demo.player.spawn.x == spawn)
        return SELFTEST_ERR_MOTION;
    SELFTEST_TRY(selftest_drive_room(rover, SELFTEST_SEAT_TICKS - SELFTEST_WHEEL_TICKS));
    SELFTEST_TRY(selftest_remote_roll(rover));
    return rover_draw(rover, false) == ROVER_OK ? SELFTEST_OK : SELFTEST_ERR_RUN;
}

selftest_status_t selftest_adaptive_quality(rover_t *rover)
{
    if (!rover || rover->quality.budget_ns == 0 || rover->quality.level != QUALITY_HIGH)
        return SELFTEST_ERR_ARG;
    if (rover_draw(rover, false) != ROVER_OK)
        return SELFTEST_ERR_RUN;
    uint64_t high_draws = rover->renderer.stats.draw_calls;

    quality_interrupt(&rover->quality);
    quality_level_t tier = selftest_quality_overload(&rover->quality, SELFTEST_QUALITY_WORK_FRAMES);
    if (tier != QUALITY_BALANCED)
        return SELFTEST_ERR_RUN;
    size_t settled_window = SELFTEST_QUALITY_SETTLE_FRAMES + SELFTEST_QUALITY_WORK_FRAMES;
    if (selftest_quality_overload(&rover->quality, settled_window) != QUALITY_LOW)
        return SELFTEST_ERR_RUN;
    if (rover_draw(rover, false) != ROVER_OK)
        return SELFTEST_ERR_RUN;
    uint64_t low_draws = rover->renderer.stats.draw_calls;
    fprintf(stderr, "self-test adaptive quality draws: high %" PRIu64 ", low %" PRIu64 "\n",
            high_draws, low_draws);
    return low_draws > 0 && low_draws < high_draws ? SELFTEST_OK : SELFTEST_ERR_RUN;
}

selftest_status_t selftest_picture(rover_t *rover, const char *frame_path)
{
    if (rover == NULL)
        return SELFTEST_ERR_ARG;
    selftest_frame_t frame = { .pixels = NULL };

    selftest_status_t status = selftest_capture(rover, &frame);
    if (status == SELFTEST_OK)
        status = selftest_judge(&frame, frame_path);
    free(frame.pixels);
    window_swap(rover->window);
    return status;
}

static selftest_status_t selftest_draw_scene(rover_t *rover, const char *frame_path)
{
    assert(rover);
    if (rover_draw(rover, true) != ROVER_OK)
        return SELFTEST_ERR_RUN;
    bool warm = rover->warm_limit_ns != 0;
    if (warm)
        SELFTEST_TRY(selftest_warm_detail(rover));
    if (rover_draw(rover, false) != ROVER_OK)
        return SELFTEST_ERR_RUN;
    if (rover->demo.host.hybrid_reflections &&
        (!rover->renderer.planar.captures || !rover->renderer.planar.snapshot.framebuffer))
        return SELFTEST_ERR_RUN;
    SELFTEST_TRY(selftest_picture(rover, frame_path));
    SELFTEST_TRY(selftest_shadow_toggle(rover));
    if (rover->quality.level == QUALITY_LOW)
        SELFTEST_TRY(selftest_low_quality(rover));
    if (warm)
        SELFTEST_TRY(selftest_preview_detail(rover));
    return SELFTEST_OK;
}

static selftest_status_t selftest_warm_detail(rover_t *rover)
{
    assert(rover && rover->warm_limit_ns);
    demo_t *demo = &rover->demo;
    if (!demo->staged_trim.vertices || (!rover->lean_lod && !demo->staged_fine.vertices))
        return SELFTEST_ERR_RUN;
    perf_render_t idle = {.gpu_supported = true, .gpu_available = true, .gpu_fresh = true};
    rover_warm_detail(rover, &idle, 0);
    if (mesh_is_live(demo->crate_trim))
        return SELFTEST_ERR_RUN;
    rover_warm_detail(rover, &idle, 0);
    if (!mesh_is_live(demo->crate_trim) || demo->staged_trim.vertices ||
        mesh_is_live(demo->crate_fine))
        return SELFTEST_ERR_RUN;
    return SELFTEST_OK;
}

static selftest_status_t selftest_preview_detail(rover_t *rover)
{
    assert(rover && !rover->demo.show_queue);
    demo_t *demo = &rover->demo;
    uint32_t trim = demo->crate_trim.vao;
    demo->show_queue = true;
    rover_status_t status = rover_draw(rover, false);
    demo->show_queue = false;
    if (status != ROVER_OK || !render_device_is_ok() || demo->crate_trim.vao != trim ||
        demo->staged_fine.vertices || (!rover->lean_lod && !mesh_is_live(demo->crate_fine)))
        return SELFTEST_ERR_RUN;
    fprintf(stderr, "self-test warm detail reused staged meshes\n");
    return SELFTEST_OK;
}

static selftest_status_t selftest_low_quality(rover_t *rover)
{
    assert(rover);
    if (rover_draw(rover, false) != ROVER_OK)
        return SELFTEST_ERR_RUN;
    uint64_t low_draws = rover->renderer.stats.draw_calls;
    quality_level_t preset = rover->quality.level;
    rover->quality.level = QUALITY_HIGH;
    rover_status_t status = rover_draw(rover, false);
    rover->quality.level = preset;
    if (status != ROVER_OK)
        return SELFTEST_ERR_RUN;
    uint64_t high_draws = rover->renderer.stats.draw_calls;
    fprintf(stderr, "self-test quality draws: low %" PRIu64 ", high %" PRIu64 "\n",
            low_draws, high_draws);
    return low_draws < high_draws ? SELFTEST_OK : SELFTEST_ERR_RUN;
}

static quality_level_t selftest_quality_overload(quality_t *quality, size_t count)
{
    assert(quality && quality->budget_ns);
    quality_frame_t overload = {
        .cadence_ns = quality->budget_ns,
        .cpu_ns = quality->budget_ns + 1
    };
    for (size_t frame = 0; frame < count; ++frame)
        quality_sample_frame(quality, overload);
    return quality->level;
}

static selftest_status_t selftest_drive_room(rover_t *rover, size_t ticks)
{
    assert(rover && rover->convoy);
    assert(ticks <= SELFTEST_SEAT_TICKS);
    for (size_t tick = 0; tick < ticks; ++tick) {
        if (rover_tick(rover) != ROVER_OK)
            return SELFTEST_ERR_RUN;
        input_end_frame(&rover->input);
    }
    return SELFTEST_OK;
}

static selftest_status_t selftest_remote_roll(rover_t *rover)
{
    assert(rover && rover->convoy);
    const wheel_rig_t *rig = convoy_remote_rig(rover->convoy);
    if (!rig || rig->count != SELFTEST_TRUCK_WHEELS || !convoy_is_live(rover->convoy))
        return SELFTEST_ERR_MOTION;
    size_t node = NN_NONE;
    nn_ref_t axle = rig->wheels[SELFTEST_STEERING_WHEELS].node;
    if (scene_resolve_ref(&rover->scene, &node, axle) != SCENE_OK)
        return SELFTEST_ERR_RUN;
    quat_t before = rover->scene.nodes[node].rotation;
    SELFTEST_TRY(selftest_drive_room(rover, SELFTEST_WHEEL_TICKS));
    quat_t after = rover->scene.nodes[node].rotation;
    float dot = vec_dot(before.imaginary, after.imaginary) + before.w * after.w;
    return fabsf(dot) < SELFTEST_ROLL_DOT_MAX ? SELFTEST_OK : SELFTEST_ERR_MOTION;
}

static selftest_status_t selftest_forward(rover_t *rover)
{
    size_t player = rover->demo.player.node;
    vec3_t start = selftest_position(rover, player);

    SELFTEST_TRY(selftest_hold(rover, DEMO_ACTION_FORWARD, (size_t)SELFTEST_FORWARD_STEPS));

    vec3_t delta = vec_sub(selftest_position(rover, player), start);
    selftest_log("forward delta", delta);
    if (delta.z >= -SELFTEST_MOVE_M || fabsf(delta.x) >= fabsf(delta.z))
        return SELFTEST_ERR_MOTION;
    if (!selftest_camera_is_behind(rover))
        return SELFTEST_ERR_MOTION;
    return SELFTEST_OK;
}

static selftest_status_t selftest_axles(rover_t *rover)
{
    vec3_t forward = vec_zero();
    if (scene_planar_forward(&rover->scene, &forward, rover->demo.player.node) != SCENE_OK ||
        forward.x <= 0 || forward.z >= 0 || rover->demo.rig.count != SELFTEST_TRUCK_WHEELS)
        return SELFTEST_ERR_MOTION;
    selftest_log("truck heading", forward);
    for (size_t i = 0; i < rover->demo.rig.count; ++i) {
        size_t node = NN_NONE;
        nn_ref_t pivot = rover->demo.rig.wheels[i].node;
        if (scene_resolve_ref(&rover->scene, &node, pivot) != SCENE_OK)
            return SELFTEST_ERR_RUN;
        mat4_t local = rover->scene.nodes[node].local;
        /* Rolling turns local up. Only the front pair turn their axles, too. */
        bool turned = fabsf(mat_right(local).z) > SELFTEST_STEER_Z_MIN;
        if (mat_up_axis(local).y > SELFTEST_ROLL_Y_MAX ||
            turned != (i < SELFTEST_STEERING_WHEELS))
            return SELFTEST_ERR_MOTION;
    }
    return SELFTEST_OK;
}

static selftest_status_t selftest_bounce(rover_t *rover, uint64_t previous)
{
    for (size_t i = 0; i < INDIRECT_PROBES; ++i) {
        if (rover_draw(rover, false) != ROVER_OK)
            return SELFTEST_ERR_RUN;
        if (rover->indirect.field && indirect_revision(&rover->indirect) != previous)
            break;
    }
    const indirect_field_t *field = rover->indirect.field;
    if (!field || rover->indirect.baked == 0 || indirect_revision(&rover->indirect) == previous)
        return SELFTEST_ERR_RUN;
    if (previous)
        return SELFTEST_OK;
    /* A white work lamp on the orange crate should give more red than blue. */
    for (size_t i = 0; i < INDIRECT_COEFFICIENTS; i += INDIRECT_CHANNELS * INDIRECT_TERMS) {
        if (field->coefficients[i] > field->coefficients[i + 2 * INDIRECT_TERMS])
            return SELFTEST_OK;
    }
    return SELFTEST_ERR_RUN;
}

static selftest_status_t selftest_truck(rover_t *rover)
{
    SELFTEST_TRY(selftest_reset(rover));
    input_t *input = &rover->input;
    input_script_enable(input, false);
    input_feed_key(input, INPUT_KEY_W, true);
    input_feed_key(input, INPUT_KEY_D, true);
    for (size_t step = 0; step < SELFTEST_TRUCK_TURN_STEPS; ++step) {
        if (rover_tick(rover) != ROVER_OK)
            return SELFTEST_ERR_RUN;
        input_end_frame(input);
    }
    SELFTEST_TRY(selftest_axles(rover));
#ifdef NN3D_ROVER_SHADOW_REGIONS
    /* Prime the cache in motion so braking exercises a partial refresh. */
    if (rover_draw(rover, false) != ROVER_OK)
        return SELFTEST_ERR_RUN;
#endif
    input_feed_key(input, INPUT_KEY_W, false);
    input_feed_key(input, INPUT_KEY_D, false);
    input_feed_key(input, INPUT_KEY_LSHIFT, true);
    for (size_t step = 0; step < SELFTEST_TRUCK_BRAKE_STEPS; ++step) {
        if (rover_tick(rover) != ROVER_OK)
            return SELFTEST_ERR_RUN;
        input_end_frame(input);
    }
    input_feed_key(input, INPUT_KEY_LSHIFT, false);
    vec3_t velocity = vec_zero();
    if (physics_velocity(&rover->physics, &velocity, rover->demo.player.body) != PHYSICS_OK)
        return SELFTEST_ERR_RUN;
    selftest_log("truck braked", velocity);
#ifdef NN3D_ROVER_SHADOW_REGIONS
    SELFTEST_TRY(selftest_truck_shadow(rover));
#endif
    return vec_length(velocity) < SELFTEST_STOP_SPEED_MPS ? SELFTEST_OK : SELFTEST_ERR_MOTION;
}

#ifdef NN3D_ROVER_SHADOW_REGIONS
static selftest_status_t selftest_truck_shadow(rover_t *rover)
{
    assert(rover && rover->demo.truck);
    /* A probe sweep can draw several more frames, replacing the braking region. */
    if (rover_draw(rover, false) != ROVER_OK)
        return SELFTEST_ERR_RUN;
    const render_shadow_history_t *history = &rover->renderer.shadow_history;
    if (!history->revision || history->cascades || rover->demo.daylight_active)
        return SELFTEST_OK;
    if (history->region_mask != 1)
        return SELFTEST_ERR_RUN;
    render_shadow_region_t region = history->regions[0];
    fprintf(stderr, "truck shadow: %" PRId32 " x %" PRId32 " of %" PRIu32 " square\n",
            region.right - region.left, region.top - region.bottom, history->tile_px);
    return SELFTEST_OK;
}
#endif

static selftest_status_t selftest_parking_brake(rover_t *rover)
{
    assert(rover);
    input_t *input = &rover->input;
    input_script_enable(input, false);
    input_feed_key(input, INPUT_KEY_SPACE, true);
    bool pressed = input_is_pressed(input, DEMO_ACTION_PARKING_BRAKE);
    input_end_frame(input);
    bool held = input_axis(input, DEMO_ACTION_PARKING_BRAKE) > 0;
    input_feed_key(input, INPUT_KEY_SPACE, false);
    if (!pressed || !held || input_axis(input, DEMO_ACTION_PARKING_BRAKE) != 0)
        return SELFTEST_ERR_RUN;
    return SELFTEST_OK;
}

static selftest_status_t selftest_push(rover_t *rover)
{
    size_t index = rover->demo.course.push_prop;
    if (index >= rover->demo.course.prop_count) {
        fprintf(stderr, "push test requires a push-crate in the course\n");
        return SELFTEST_ERR_MOTION;
    }
    demo_slot_t crate = rover->demo.props[index];
    if (rover->indirect.live > 0 || rover->indirect.reflection > 0) {
        const indirect_scene_t *scene = &rover->indirect.scene;
        const indirect_sphere_t *proxy = &scene->spheres[ROVER_PUSH_PROXY];
        size_t node = NN_NONE;
        if (scene->count <= ROVER_PUSH_PROXY || !proxy->attached ||
            scene_resolve_ref(&rover->scene, &node, proxy->node) != SCENE_OK ||
            node != crate.node)
            return SELFTEST_ERR_RUN;
    }

    SELFTEST_TRY(selftest_reset(rover));
    SELFTEST_TRY(selftest_hold(rover, DEMO_ACTION_FORWARD, (size_t)SELFTEST_PUSH_STEPS));

    vec3_t now = selftest_position(rover, crate.node);
    fprintf(stderr, "crate z %.3f start %.3f\n", (double)now.z, (double)crate.spawn.z);
    if (now.z >= crate.spawn.z - SELFTEST_PUSH_M)
        return SELFTEST_ERR_MOTION;
    return SELFTEST_OK;
}

static selftest_status_t selftest_shadow_toggle(rover_t *rover)
{
    const bool modes[] = { true, false };
    if (demo_env(&rover->demo).shadow.filtered)
        return SELFTEST_ERR_RUN;
    input_script_enable(&rover->input, false);
    for (size_t idx = 0; idx < sizeof(modes) / sizeof(modes[0]); idx++) {
        input_feed_key(&rover->input, INPUT_KEY_F3, true);
        demo_status_t status = demo_begin_frame(&rover->demo, 0);
        input_feed_key(&rover->input, INPUT_KEY_F3, false);
        input_end_frame(&rover->input);
        if (status != DEMO_OK || demo_env(&rover->demo).shadow.filtered != modes[idx] ||
            rover->demo.shadow_notice_s <= 0 || rover_draw(rover, false) != ROVER_OK)
            return SELFTEST_ERR_RUN;
    }
    float notice_s = rover->demo.shadow_notice_s;
    if (demo_finish_frame(&rover->demo, notice_s) != DEMO_OK || rover->demo.shadow_notice_s != 0)
        return SELFTEST_ERR_RUN;
    return SELFTEST_OK;
}

static selftest_status_t selftest_live_frames(rover_t *rover)
{
    selftest_release_all(rover);
    for (size_t frame = 0; frame < (size_t)SELFTEST_LIVE_FRAMES; frame++) {
        bool quit = false;

        if (rover_frame(rover, &quit) != ROVER_OK || quit)
            return SELFTEST_ERR_RUN;
    }
    return SELFTEST_OK;
}

static selftest_status_t selftest_hold(rover_t *rover, demo_action_t action, size_t steps)
{
    selftest_release_all(rover);
    input_script_axis(&rover->input, (size_t)action, 1.0f);
    for (size_t step = 0; step < steps; step++) {
        if (rover_tick(rover) != ROVER_OK)
            return SELFTEST_ERR_RUN;
    }
    return SELFTEST_OK;
}

static void selftest_release_all(rover_t *rover)
{
    input_script_enable(&rover->input, true);
    for (size_t action = 0; action < (size_t)DEMO_ACTION_COUNT; action++) {
        input_script_axis(&rover->input, action, 0.0f);
        input_script_press(&rover->input, action, false);
    }
}

static selftest_status_t selftest_reset(rover_t *rover)
{
    demo_status_t reset = demo_reset(&rover->demo);
    if (reset != DEMO_OK)
        return SELFTEST_ERR_RUN;
    if (!selftest_windsock(rover, vec_make(0, -1, 0)))
        return SELFTEST_ERR_MOTION;
    for (size_t i = 0; i < PARTICLE_CAPACITY; i++) {
        size_t node = rover->demo.dust_nodes[i];
        if (rover->demo.dust.slots[i].remaining_s != 0 || rover->scene.nodes[node].visible)
            return SELFTEST_ERR_RUN;
    }
    return SELFTEST_OK;
}

static bool selftest_windsock(const rover_t *rover, vec3_t direction)
{
    const scene_t *scene = &rover->scene;
    const nn_ref_t *bands = rover->demo.wind_nodes;
    size_t mouth = NN_NONE;
    size_t tail = NN_NONE;
    if (scene_resolve_ref(scene, &mouth, bands[0]) != SCENE_OK ||
        scene_resolve_ref(scene, &tail, bands[DEMO_WINDSOCK_BANDS - 1]) != SCENE_OK)
        return false;
    if (!scene->nodes[mouth].visible || !scene->nodes[tail].visible)
        return false;
    vec3_t span = vec_sub(scene->nodes[tail].position, scene->nodes[mouth].position);
    selftest_log("windsock span", span);
    return vec_dot(span, direction) > SELFTEST_WINDSOCK_SPAN_M;
}

static vec3_t selftest_position(const rover_t *rover, size_t node)
{
    vec3_t position = vec_zero();

    if (scene_world_position(&rover->scene, &position, node) != SCENE_OK)
        return vec_zero();
    return position;
}

static void selftest_log(const char *label, vec3_t value)
{
    fprintf(stderr, "%s %.3f %.3f %.3f\n", label, (double)value.x, (double)value.y,
            (double)value.z);
}

static bool selftest_camera_is_behind(const rover_t *rover)
{
    size_t player_node = rover->demo.player.node;
    vec3_t camera = selftest_position(rover, rover->camera.node.slot);
    vec3_t player = selftest_position(rover, player_node);
    vec3_t offset = vec_sub(camera, player);
    vec3_t forward = vec_zero();

    if (scene_planar_forward(&rover->scene, &forward, player_node) != SCENE_OK)
        return false;
    selftest_log("camera offset", offset);
    if (camera.z <= player.z + SELFTEST_BEHIND_M)
        return false;
    return vec_dot(offset, forward) < 0.0f;
}

static selftest_status_t selftest_capture(rover_t *rover, selftest_frame_t *out_frame)
{
    int32_t width_px = 0;
    int32_t height_px = 0;

    window_drawable_size(rover->window, &width_px, &height_px);
    if (width_px <= 0 || height_px <= 0)
        return SELFTEST_ERR_RUN;

    out_frame->pixels = calloc((size_t)width_px * (size_t)height_px, (size_t)SELFTEST_RGBA);
    if (out_frame->pixels == NULL)
        return SELFTEST_ERR_RUN;
    out_frame->grayscale = render_post_is_live(&rover->grayscale);
    out_frame->hud_scale = window_display_scale(rover->window);
    out_frame->width_px = width_px;
    out_frame->height_px = height_px;
    if (render_read_rgba(out_frame->pixels, width_px, height_px) != RENDER_OK)
        return SELFTEST_ERR_RUN;
    return SELFTEST_OK;
}

static selftest_status_t selftest_judge(const selftest_frame_t *frame, const char *frame_path)
{
    if (!selftest_has_hud(frame))
        return SELFTEST_ERR_PICTURE;
    if (!selftest_has_sky(frame) || !selftest_has_ground(frame))
        return SELFTEST_ERR_PICTURE;
    if (frame_path == NULL)
        return SELFTEST_OK;
    return selftest_write_ppm(frame, frame_path);
}

static bool selftest_has_hud(const selftest_frame_t *frame)
{
    if (window_display_scale(NULL) != 1) {
        fprintf(stderr, "missing window scale should fall back to one\n");
        return false;
    }
    float scale = frame->hud_scale;
    if (!(scale > 0) || (float)SELFTEST_STROKE_X * scale >= (float)frame->width_px ||
        (float)SELFTEST_STROKE_Y * scale >= (float)frame->height_px) {
        fprintf(stderr, "HUD samples outside %d x %d at scale %.2f\n",
                (int)frame->width_px, (int)frame->height_px, (double)scale);
        return false;
    }
    int32_t top = frame->height_px - 1;
    const uint8_t *panel = selftest_pixel(frame, (int32_t)((float)SELFTEST_PANEL_X * scale),
                                          top - (int32_t)((float)SELFTEST_PANEL_Y * scale));
    const uint8_t *stroke = selftest_pixel(frame, (int32_t)((float)SELFTEST_STROKE_X * scale),
                                           top - (int32_t)((float)SELFTEST_STROKE_Y * scale));
    selftest_log_pixel("HUD panel", panel);
    selftest_log_pixel("HUD label", stroke);
    return panel[SELFTEST_BLUE] > panel[SELFTEST_RED] &&
           panel[SELFTEST_RED] < SELFTEST_PANEL_RED_MAX &&
           stroke[SELFTEST_RED] > SELFTEST_STROKE_RED_MIN;
}

static bool selftest_has_sky(const selftest_frame_t *frame)
{
    int32_t y = frame->height_px - 1 - frame->height_px / SELFTEST_VIEW_SLICE;
    const uint8_t *px = selftest_pixel(frame, frame->width_px / SELFTEST_CENTER_DIV, y);

    selftest_log_pixel("top pixel", px);
    if (frame->grayscale)
        return px[SELFTEST_BLUE] > SELFTEST_TOP_BLUE && px[SELFTEST_RED] == px[SELFTEST_GREEN] &&
               px[SELFTEST_RED] == px[SELFTEST_BLUE];
    return px[SELFTEST_BLUE] > (uint8_t)SELFTEST_TOP_BLUE && px[SELFTEST_BLUE] > px[SELFTEST_RED];
}

static bool selftest_has_ground(const selftest_frame_t *frame)
{
    int32_t y = frame->height_px / SELFTEST_VIEW_SLICE;
    const uint8_t *px = selftest_pixel(frame, frame->width_px / SELFTEST_CENTER_DIV, y);

    selftest_log_pixel("bottom pixel", px);
    if (frame->grayscale) {
        const uint8_t *sky = selftest_pixel(frame, frame->width_px / SELFTEST_CENTER_DIV,
                                            frame->height_px - 1 - y);
        return px[SELFTEST_RED] > 0 && px[SELFTEST_RED] < sky[SELFTEST_RED] &&
               px[SELFTEST_RED] == px[SELFTEST_GREEN] && px[SELFTEST_RED] == px[SELFTEST_BLUE];
    }
    return px[SELFTEST_BLUE] < px[SELFTEST_RED] || px[SELFTEST_BLUE] < px[SELFTEST_GREEN];
}

static void selftest_log_pixel(const char *label, const uint8_t *px)
{
    fprintf(stderr, "%s %u %u %u\n", label, (unsigned)px[SELFTEST_RED],
            (unsigned)px[SELFTEST_GREEN], (unsigned)px[SELFTEST_BLUE]);
}

static const uint8_t *selftest_pixel(const selftest_frame_t *frame, int32_t x, int32_t y)
{
    size_t idx = (size_t)y * (size_t)frame->width_px + (size_t)x;

    return frame->pixels + idx * (size_t)SELFTEST_RGBA;
}

static selftest_status_t selftest_write_ppm(const selftest_frame_t *frame, const char *path)
{
    FILE *file = fopen(path, "wb");

    if (file == NULL)
        return SELFTEST_ERR_FILE;
    fprintf(file, "P6\n%d %d\n255\n", (int)frame->width_px, (int)frame->height_px);

    bool wrote = selftest_write_rows(frame, file);
    bool closed = fclose(file) == 0;
    if (!wrote || !closed)
        return SELFTEST_ERR_FILE;
    return SELFTEST_OK;
}

static bool selftest_write_rows(const selftest_frame_t *frame, FILE *file)
{
    size_t pixel_count = (size_t)frame->width_px * (size_t)frame->height_px;

    for (size_t idx = 0; idx < pixel_count; idx++) {
        int32_t x = (int32_t)(idx % (size_t)frame->width_px);
        int32_t y = frame->height_px - 1 - (int32_t)(idx / (size_t)frame->width_px);

        if (fwrite(selftest_pixel(frame, x, y), 1, (size_t)SELFTEST_RGB, file)
            != (size_t)SELFTEST_RGB)
            return false;
    }
    return true;
}
