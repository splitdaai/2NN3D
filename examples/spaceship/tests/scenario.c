/* scenario.c drives native flight checks through the example's input and render paths. */

#include <assert.h>

#include <string.h>

#include "multiplayer.h"
#include "rewind.h"
#include "scenario.h"

/* Every gate reuses the same full ring at its authored centre and orientation. */
static bool scenario_gates(const scene_t *scene, const spaceship_course_t *course);

/* Give the delayed remote pilot a distinct magenta hull in the local chase view. */
static bool scenario_peer(scene_t *scene, const spaceship_course_t *course,
                          const spaceship_pilot_t *peer);

bool scenario_select(scenario_t *mode, const char *option)
{
    assert(mode && option);
    if (strcmp(option, "--flight") == 0)
        *mode = SCENARIO_FLIGHT;
    else if (strcmp(option, "--multiplayer") == 0)
        *mode = SCENARIO_MULTIPLAYER;
    else if (strcmp(option, "--rewind") == 0)
        *mode = SCENARIO_REWIND;
    else
        return false;
    return true;
}

void scenario_input(scenario_t mode, size_t frame, input_t *input)
{
    assert(input);
    if (mode != SCENARIO_FLIGHT || frame > SCENARIO_RESET_FRAME)
        return;
    if (frame == SCENARIO_RESET_FRAME) {
        input_feed_key(input, INPUT_KEY_R, true);
        input_feed_key(input, INPUT_KEY_F3, true);
        return;
    }
    input_feed_key(input, INPUT_KEY_D, true);
    input_feed_key(input, INPUT_KEY_SPACE, true);
    if (frame == 0) {
        input_feed_key(input, INPUT_KEY_C, true);
        input_feed_key(input, INPUT_KEY_F2, true);
        input_feed_key(input, INPUT_KEY_F3, true);
    }
}

bool scenario_simulate(scenario_t mode, spaceship_pilot_t *pilot, const spaceship_course_t *course,
                       scene_t *scene)
{
    assert(pilot && course && scene);
    const gate_course_t *gates = &course->route.course;
    if (mode == SCENARIO_REWIND)
        return spaceship_test_rewind(gates, pilot);
    if (mode == SCENARIO_MULTIPLAYER) {
        spaceship_pilot_t peer = {0};
        return spaceship_test_multiplayer(gates, pilot, &peer) &&
               scenario_peer(scene, course, &peer);
    }
    return true;
}

bool scenario_check(size_t frame, const spaceship_pilot_t *pilot, const spaceship_course_t *course,
                    const render_pass_t *pass)
{
    assert(pilot && course && pass && pass->scene && pass->camera);
    const windsock_t *wind = &course->wind;
    vec3_t ship = {0};
    vec3_t eye = {0};
    size_t camera = pass->camera->node.slot;
    if (!scenario_gates(pass->scene, course) ||
        scene_world_position(pass->scene, &ship, course->ship) != SCENE_OK ||
        scene_world_position(pass->scene, &eye, camera) != SCENE_OK ||
        pass->camera->flight_wide != pilot->wide ||
        pass->env.shadow.strength <= 0 ||
        pass->env.shadow.filtered != (frame >= SCENARIO_RESET_FRAME))
        return false;
    if (frame + 1 == SCENARIO_RESET_FRAME)
        return ship.x > 0.5f && ship.y > 61 && ship.z < -1 &&
               vec_length(vec_sub(eye, ship)) < 11 &&
               pilot->state.roll_rad < 0 && !pilot->wide && windsock_label(wind) != NULL;
    if (frame == SCENARIO_RESET_FRAME)
        return ship.x == 0 && ship.y == 60 && ship.z == 0 && pilot->wide &&
               vec_near(eye, vec_make(0, 63.8f, 13), 0.001f) &&
               pilot->state.motion.speed_mps == 0 && pilot->run.next == 0 &&
               windsock_label(wind) == NULL;
    if (frame <= SCENARIO_RESET_FRAME || pilot->state.motion.speed_mps < 10)
        return true;
    vec3_t first = {0};
    vec3_t last = {0};
    return scene_world_position(pass->scene, &first, course->bands[0]) == SCENE_OK &&
           scene_world_position(pass->scene, &last, course->bands[WINDSOCK_BANDS - 1]) ==
               SCENE_OK &&
           first.z > ship.z && last.z - first.z > 0.25f &&
           eye.y > ship.y && eye.z > ship.z + 2 &&
           mat_forward(pass->scene->nodes[camera].world).z < 0;
}

static bool scenario_gates(const scene_t *scene, const spaceship_course_t *course)
{
    assert(scene && course);
    if (!mesh_is_live(course->gate) || course->gate.index_count != 8 * course->rail.index_count)
        return false;
    size_t seen = 0;
    for (size_t i = 0; i < scene->count; ++i) {
        const scene_node_t *node = scene->nodes + i;
        if (!node->occupied || node->mesh.vao != course->gate.vao)
            continue;
        if (!node->visible || seen >= SPACESHIP_GATE_COUNT)
            return false;
        gate_t gate = course->route.records[seen++];
        if (!vec_near(mat_translation(node->world), gate.center, 0.001f) ||
            !vec_near(mat_forward(node->world), gate.facing, 0.001f))
            return false;
    }
    return seen == SPACESHIP_GATE_COUNT;
}

static bool scenario_peer(scene_t *scene, const spaceship_course_t *course,
                          const spaceship_pilot_t *peer)
{
    assert(scene && course && peer);
    size_t node = NN_NONE;
    scene_material_t material = scene_material_default();
    material.tint = vec_make(0.85f, 0.02f, 0.65f);
    material.emissive = vec_make(0.42f, 0, 0.32f);
    material.emissive_strength = 1;
    quat_t rotation = flight_rotation(&peer->state);
    return scene_add(scene, &node, NN_NONE) == SCENE_OK &&
           scene_set_drawable(scene, node, course->hull, course->white) == SCENE_OK &&
           scene_set_material(scene, node, material) == SCENE_OK &&
           scene_set_position_immediate(scene, node, peer->state.motion.position) == SCENE_OK &&
           scene_set_rotation_immediate(scene, node, rotation) == SCENE_OK;
}
