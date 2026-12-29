/* Fixed-step scene poses and frame-by-frame chase view, shared by play and headless checks. */
#include <math.h>

#include "view.h"

static const camera_flight_cfg_t FLIGHT_CAMERA = {
    .close_arm = {.distance_m = 8.8f, .height_m = 2.45f},
    .wide_arm = {.distance_m = 13, .height_m = 3.8f},
    .speed_s = 0.02f, .lead_m = 4, .look_height_m = 0.8f, .floor_m = 2
};

/* Place the view in a nearby cell while leaving pilot and route coordinates absolute. */
static bool view_center(scene_t *scene, vec3_t *local, vec3_t position);

/* Write the current hull and three connected bands in their local spaces. */
static bool view_pose(scene_t *scene, const spaceship_course_t *course,
                      const flight_state_t *state);

bool spaceship_view_init(spaceship_view_t *view)
{
    static const camera_cfg_t camera = {
        .lens = {0.91f, 0.18f, 6500},
        .chase = {.min_length_m = 0.2f, .terrain_samples = 1}
    };
    size_t node = NN_NONE;
    return scene_init(&view->scene) == SCENE_OK &&
           scene_add(&view->scene, &node, NN_NONE) == SCENE_OK &&
           camera_init(&view->camera, camera) == CAMERA_OK &&
           scene_capture_ref(&view->scene, &view->camera.node, node) == SCENE_OK;
}

bool spaceship_view_snap(spaceship_view_t *view, const spaceship_course_t *course,
                         const spaceship_pilot_t *pilot)
{
    view->previous_speed_mps = pilot->state.motion.speed_mps;
    view->consumed_look = false;
    if (!view_pose(&view->scene, course, &pilot->state))
        return false;
    scene_update_changed(&view->scene);
    return scene_snapshot(&view->scene) == SCENE_OK;
}

bool spaceship_view_step(spaceship_view_t *view, spaceship_course_t *course,
                         spaceship_pilot_t *pilot, flight_t *controller)
{
    view->previous_speed_mps = pilot->state.motion.speed_mps;
    /* Start rotation interpolation at the already previewed look, so consuming the
     * drag cannot pull the camera back for a tick. Never edit a simulation endpoint. */
    const physics_kinematic_t *motion = &pilot->state.motion;
    vec3_t angles = {motion->pitch_rad, motion->yaw_rad, pilot->state.roll_rad};
    view->consumed_look = flight_preview_look(controller, &angles);
    if (view->consumed_look)
        view->look_start = quat_from_euler(angles);
    return scene_snapshot(&view->scene) == SCENE_OK &&
           spaceship_tick(pilot, controller, &course->route.course, SHIP_CLOCK.step_s) &&
           spaceship_wind(&course->wind, &pilot->state, SHIP_CLOCK.step_s) &&
           view_pose(&view->scene, course, &pilot->state);
}

bool spaceship_view_present(spaceship_view_t *view, const spaceship_course_t *course,
                            const spaceship_pilot_t *pilot, spaceship_frame_t frame)
{
    float alpha = frame.alpha;
    float previous = view->previous_speed_mps;
    camera_flight_t target = {
        .speed_mps = previous + alpha * (pilot->state.motion.speed_mps - previous),
        .toggle = pilot->wide != view->camera.flight_wide
    };
    scene_t *display = &view->display;
    if (scene_interpolate_changed(&view->scene, display, alpha) != SCENE_OK ||
        scene_world_position(display, &target.position_m, course->ship) != SCENE_OK ||
        scene_euler(display, &target.euler_rad, course->ship) != SCENE_OK)
        return false;
    if (view->consumed_look) {
        quat_t end = flight_rotation(&pilot->state);
        target.euler_rad = quat_euler(quat_nlerp(view->look_start, end, alpha));
    }
    bool preview = flight_preview_look(frame.controller, &target.euler_rad);
    if (preview || view->consumed_look) {
        quat_t pose = quat_from_euler(target.euler_rad);
        if (scene_set_rotation_immediate(display, course->ship, pose) != SCENE_OK)
            return false;
    }
    if (camera_step_flight(&view->camera, display, FLIGHT_CAMERA, target) != CAMERA_OK)
        return false;
    scene_update_changed(display);
    return true;
}

static bool view_center(scene_t *scene, vec3_t *local, vec3_t position)
{
    static const double cell_m = 1024;
    scene_point_t ship = {position.x, position.y, position.z};
    if (scene_to_local(scene, local, ship) != SCENE_OK)
        return false;
    if (fabs(local->x) <= cell_m && fabs(local->z) <= cell_m)
        return true;
    /* Snap on a fixed grid only at crossings. Preserve the camera's vertical floor. */
    scene_point_t origin = {
        .x = round(ship.x / cell_m) * cell_m, .z = round(ship.z / cell_m) * cell_m
    };
    return scene_rebase(scene, origin) == SCENE_OK &&
           scene_to_local(scene, local, ship) == SCENE_OK;
}

static bool view_pose(scene_t *scene, const spaceship_course_t *course,
                      const flight_state_t *state)
{
    static const vec3_t anchor = {0, 0.1f, 1.25f};
    static const float cube_half = 0.5f;
    vec3_t local;
    if (!view_center(scene, &local, state->motion.position) ||
        scene_set_position(scene, course->ship, local) != SCENE_OK ||
        scene_set_rotation(scene, course->ship, flight_rotation(state)) != SCENE_OK)
        return false;
    windsock_pose_t pose = windsock_pose(&course->wind, anchor);
    for (size_t i = 0; i < WINDSOCK_BANDS; ++i) {
        size_t node = course->bands[i];
        windsock_transform_t band = pose.bands[i];
        if (scene_set_position(scene, node, band.position) != SCENE_OK ||
            scene_set_rotation(scene, node, band.rotation) != SCENE_OK ||
            scene_set_scale(scene, node, vec_scale(band.scale, cube_half)) != SCENE_OK)
            return false;
    }
    return true;
}
