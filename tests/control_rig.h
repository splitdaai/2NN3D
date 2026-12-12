#ifndef NN_TEST_CONTROL_RIG_H
#define NN_TEST_CONTROL_RIG_H

#include "nn3d/control.h"

enum {
    CONTROL_TEST_FORWARD = 0,
    CONTROL_TEST_STRAFE = 1,
    CONTROL_TEST_RISE = 2,
    CONTROL_TEST_LOOK_X = 3,
    CONTROL_TEST_LOOK_Y = 4,
    CONTROL_TEST_JUMP = 5,
    CONTROL_TEST_ACTIONS
};

extern const float CONTROL_TEST_STEP_S;
extern const float CONTROL_TEST_RADIUS_M;

/* One sphere body resting on flat ground with a controller bound to it. */
typedef struct {
    scene_t scene;
    physics_world_t physics;
    terrain_t terrain;
    input_t input;
    control_t control;
    size_t node;
    size_t body;
} control_rig_t;

/* Builds the rig with scripted input and lets the sphere settle.
 * False when setup fails; the caller still calls test_control_rig_deinit. */
bool test_control_rig_init(control_rig_t *rig);

/* Releases the rig's terrain. */
void test_control_rig_deinit(control_rig_t *rig);

/* Add the dynamic sphere at the rig's root and bind its controller. */
bool test_control_add_player(control_rig_t *rig);

#endif
