/* Fixed-step scene poses and frame-by-frame chase view, shared by play and headless checks. */
#include <assert.h>

#include "view.h"

static const camera_flight_cfg_t FLIGHT_CAMERA = {
    .close_arm = {.distance_m = 8.8f, .height_m = 2.45f},
    .wide_arm = {.distance_m = 13, .height_m = 3.8f},
    .speed_s = 0.02f, .lead_m = 4, .look_height_m = 0.8f, .floor_m = 2
};

/* Pose the borrowed scene. Require all pointers. Report a bad hull or band. */
static view_status_t view_pose(scene_t *scene, const spaceship_course_t *course,
                               const flight_state_t *state);

view_status_t spaceship_view_init(spaceship_view_t *view)
{
    static const camera_cfg_t camera = {
        .lens = {0.91f, 0.18f, 6500},
        .chase = {.min_length_m = 0.2f, .terrain_samples = 1}
    };
    if (!view)
        return VIEW_ERR_ARG;
    size_t node = NN_NONE;
    if (scene_init(&view->scene) != SCENE_OK ||
        scene_add(&view->scene, &node, NN_NONE) != SCENE_OK)
        return VIEW_ERR_SCENE;
    if (camera_init(&view->camera, camera) != CAMERA_OK)
        return VIEW_ERR_CAMERA;
    if (scene_capture_ref(&view->scene, &view->camera.node, node) != SCENE_OK)
        return VIEW_ERR_SCENE;
    return VIEW_OK;
}

view_status_t spaceship_view_snap(spaceship_view_t *view, const spaceship_course_t *course,
                                  const spaceship_pilot_t *pilot)
{
    if (!view || !course || !pilot)
        return VIEW_ERR_ARG;
    view->previous_speed_mps = pilot->state.motion.speed_mps;
    view->look = (flight_look_t){0};
    view_status_t status = view_pose(&view->scene, course, &pilot->state);
    if (status != VIEW_OK)
        return status;
    scene_update_changed(&view->scene);
    return scene_snapshot(&view->scene) == SCENE_OK ? VIEW_OK : VIEW_ERR_SNAPSHOT;
}

view_status_t spaceship_view_step(spaceship_view_t *view, spaceship_course_t *course,
                                  spaceship_pilot_t *pilot, flight_t *controller)
{
    if (!view || !course || !pilot || !controller)
        return VIEW_ERR_ARG;
    view->previous_speed_mps = pilot->state.motion.speed_mps;
    view->look = flight_snapshot_look(controller);
    if (scene_snapshot(&view->scene) != SCENE_OK)
        return VIEW_ERR_SNAPSHOT;
    if (spaceship_tick(pilot, controller, &course->route.course, SHIP_CLOCK.step_s) != PILOT_OK)
        return VIEW_ERR_PILOT;
    if (!spaceship_wind(&course->wind, &pilot->state, SHIP_CLOCK.step_s))
        return VIEW_ERR_WIND;
    return view_pose(&view->scene, course, &pilot->state);
}

view_status_t spaceship_view_present(spaceship_view_t *view, const spaceship_course_t *course,
                                     const spaceship_pilot_t *pilot, spaceship_frame_t frame)
{
    if (!view || !course || !pilot)
        return VIEW_ERR_ARG;
    float alpha = frame.alpha;
    float previous = view->previous_speed_mps;
    camera_flight_t target = {
        .speed_mps = previous + alpha * (pilot->state.motion.speed_mps - previous),
        .toggle = pilot->wide != view->camera.flight_wide
    };
    scene_t *display = &view->display;
    if (scene_interpolate_changed(&view->scene, display, alpha) != SCENE_OK)
        return VIEW_ERR_INTERPOLATION;
    if (scene_world_position(display, &target.position_m, course->ship) != SCENE_OK ||
        scene_euler(display, &target.euler_rad, course->ship) != SCENE_OK)
        return VIEW_ERR_HULL;
    if (flight_present_look(frame.controller, &target.euler_rad, view->look, alpha)) {
        quat_t pose = quat_from_euler(target.euler_rad);
        if (scene_set_rotation_immediate(display, course->ship, pose) != SCENE_OK)
            return VIEW_ERR_HULL;
    }
    if (camera_step_flight(&view->camera, display, FLIGHT_CAMERA, target) != CAMERA_OK)
        return VIEW_ERR_CAMERA;
    scene_update_changed(display);
    return VIEW_OK;
}

static view_status_t view_pose(scene_t *scene, const spaceship_course_t *course,
                               const flight_state_t *state)
{
    static const vec3_t anchor = {0, 0.1f, 1.25f};
    static const float cube_half = 0.5f;
    static const double cell_m = 1024;
    assert(scene && course && state);
    vec3_t position = state->motion.position;
    scene_point_t ship = {position.x, position.y, position.z};
    vec3_t local = {0};
    if (scene_center_xz(scene, &local, ship, cell_m) != SCENE_OK ||
        scene_set_position(scene, course->ship, local) != SCENE_OK ||
        scene_set_rotation(scene, course->ship, flight_rotation(state)) != SCENE_OK)
        return VIEW_ERR_HULL;
    windsock_pose_t pose = windsock_pose(&course->wind, anchor);
    for (size_t i = 0; i < WINDSOCK_BANDS; ++i) {
        size_t node = course->bands[i];
        windsock_transform_t band = pose.bands[i];
        if (scene_set_position(scene, node, band.position) != SCENE_OK ||
            scene_set_rotation(scene, node, band.rotation) != SCENE_OK ||
            scene_set_scale(scene, node, vec_scale(band.scale, cube_half)) != SCENE_OK)
            return VIEW_ERR_BAND;
    }
    return VIEW_OK;
}
