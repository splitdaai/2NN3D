#ifndef NN_CONTROL_REPLAY_H
#define NN_CONTROL_REPLAY_H

#include <stddef.h>

#include "nn3d/control.h"
#include "nn3d/ease.h"

/* Local checkpoint for a dynamic body on a TRS root. Bindings and configuration
 * remain fixed during replay. Supply fresh input each tick. The root quaternion
 * carries look angles. Keep the fixed binding through drive, followed by the
 * complete mutable tail starting at jump_latched or vehicle. A runtime field before drive
 * would not be saved. Do not send this native representation over the network. */
typedef struct {
    physics_body_t body;
    nn_ref_t ref;
    vec3_t position;
    vec3_t scale;
    quat_t rotation;
    unsigned char runtime[sizeof(control_t) - offsetof(control_t, jump_latched)];
    bool vehicle_enabled;
} control_state_t;

typedef struct {
    vec3_t position; /* Interpolated position of the corrected root. */
    float frequency_hz;
    float dt_s;
} control_frame_t;

/* Capture the body, active TRS and entire mutable controller tail. */
control_status_t control_save(const control_t *control, control_state_t *out);

/* Restore a local checkpoint only to its original live binding and movement mode. Pending sensor
 * transitions and contact reports stay with the world. Refreshes scene matrices. */
control_status_t control_restore(control_t *control, const control_state_t *state);

/* Keep the old drawn position as a presentation offset after a correction.
 * Errors larger than snap_m clear the offset and its velocity. */
control_status_t control_correct(ease_spring_vec_t *error, vec3_t drawn, vec3_t simulated,
                                 float snap_m);

/* Decay the offset on a separate display graph. Rejecting a nonfinite result
 * leaves the display and spring unchanged. Apply local holds to presentation only.
 * The authoritative and predicted fixed clocks must keep advancing together. */
control_status_t control_present(const control_t *control, scene_t *display,
                                 ease_spring_vec_t *error, control_frame_t frame);

#endif /* NN_CONTROL_REPLAY_H */
