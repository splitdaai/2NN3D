/* control_replay.c: local restoration and presentation of a predicted controller. */

#include <math.h>
#include <string.h>

#include "nn3d/control_replay.h"
#include "control_internal.h"

/* Check the checkpoint against both current lifetimes. */
static bool control_is_compatible(const control_t *control, const control_state_t *state);

/* Reject any nonfinite component before publishing a display correction. */
static bool control_is_finite(vec3_t value);

control_status_t control_save(const control_t *control, control_state_t *out)
{
    if (!out || !control_has_dynamic_root(control))
        return CONTROL_ERR_ARG;
    const scene_t *scene = control->cfg.scene;
    const physics_world_t *world = control->cfg.physics;
    const scene_node_t *root = &scene->nodes[control->node.slot];
    out->ref = control->body;
    out->position = root->position;
    out->rotation = root->rotation;
    out->scale = root->scale;
    out->body = world->bodies[control->body.slot];
    out->vehicle_enabled = control->vehicle_enabled;
    memcpy(out->runtime, (const unsigned char *)control + offsetof(control_t, jump_latched),
           sizeof(out->runtime));
    return CONTROL_OK;
}

control_status_t control_restore(control_t *control, const control_state_t *state)
{
    if (!control_is_compatible(control, state))
        return CONTROL_ERR_ARG;
    scene_t *scene = control->cfg.scene;
    size_t node = control->node.slot;
    scene_node_t *root = &scene->nodes[node];
    root->position = state->position;
    root->rotation = state->rotation;
    root->scale = state->scale;
    root->previous.valid = false;
    /* A pending trigger handoff belongs to the live world. Restoring an old
     * pair row can erase an overlap or revive a peer removed since capture. */
    physics_world_t *world = control->cfg.physics;
    physics_body_t *live = &world->bodies[state->ref.slot];
    physics_body_t restored = state->body;
    restored.was_trigger = live->was_trigger;
    memcpy(restored.pairs, live->pairs, sizeof(restored.pairs));
    *live = restored;
    memcpy((unsigned char *)control + offsetof(control_t, jump_latched), state->runtime,
           sizeof(state->runtime));
    scene_update(scene);
    return CONTROL_OK;
}

control_status_t control_correct(ease_spring_vec_t *error, vec3_t drawn, vec3_t simulated,
                                 float snap_m)
{
    if (!error || !isfinite(snap_m) || snap_m < 0)
        return CONTROL_ERR_ARG;
    /* Compare before narrowing. Even finite positions can overflow a float
     * subtraction, and squaring very small offsets can underflow to zero. */
    double x = (double)drawn.x - simulated.x;
    double y = (double)drawn.y - simulated.y;
    double z = (double)drawn.z - simulated.z;
    double squared = x * x + y * y + z * z;
    if (!isfinite(squared))
        return CONTROL_ERR_ARG;
    vec3_t offset = vec_zero();
    if (squared <= (double)snap_m * snap_m)
        offset = vec_sub(drawn, simulated);
    *error = (ease_spring_vec_t){.value = offset};
    return CONTROL_OK;
}

control_status_t control_present(const control_t *control, scene_t *display,
                                 ease_spring_vec_t *error, control_frame_t frame)
{
    if (!control_has_dynamic_root(control) || !display || !error || display == control->cfg.scene ||
        !isfinite(frame.frequency_hz) || frame.frequency_hz <= 0 ||
        !isfinite(frame.dt_s) || frame.dt_s < 0)
        return CONTROL_ERR_ARG;
    size_t node = NN_NONE;
    if (scene_resolve_ref(display, &node, control->node) != SCENE_OK)
        return CONTROL_ERR_SCENE;
    if (display->nodes[node].parent != NN_NONE)
        return CONTROL_ERR_SCENE;
    const ease_spring_tuning_t tuning = {
        .frequency_hz = frame.frequency_hz, .damping_ratio = 1
    };
    ease_spring_vec_t next = ease_spring_vec(*error, vec_zero(), tuning, frame.dt_s);
    vec3_t drawn = vec_add(frame.position, next.value);
    if (!control_is_finite(drawn) || !control_is_finite(next.velocity))
        return CONTROL_ERR_ARG;
    /* The display can carry a manual basis even when the simulation root uses TRS. */
    const scene_node_t *root = &display->nodes[node];
    scene_status_t status = SCENE_OK;
    if (root->pose == SCENE_POSE_MANUAL) {
        mat4_t local = mat_replace_translation(root->local, drawn);
        status = scene_set_local(display, node, local);
    } else {
        status = scene_set_position_immediate(display, node, drawn);
    }
    if (status != SCENE_OK)
        return CONTROL_ERR_SCENE;
    scene_update(display);
    *error = next;
    return CONTROL_OK;
}

bool control_has_dynamic_root(const control_t *control)
{
    if (!control || control->drive != CONTROL_DRIVE_PHYSICS)
        return false;
    const scene_t *scene = control->cfg.scene;
    const physics_world_t *world = control->cfg.physics;
    if (!world || !scene || world->scene != scene)
        return false;
    size_t node = NN_NONE;
    size_t index = NN_NONE;
    if (scene_resolve_ref(scene, &node, control->node) != SCENE_OK ||
        physics_resolve_ref(world, &index, control->body) != PHYSICS_OK)
        return false;
    const scene_node_t *root = &scene->nodes[node];
    const physics_body_t *body = &world->bodies[index];
    return body->inverse_mass > 0 && root->parent == NN_NONE && root->pose == SCENE_POSE_TRS &&
           !body->trigger && body->node.slot == node &&
           body->node.generation == control->node.generation;
}

static bool control_is_compatible(const control_t *control, const control_state_t *state)
{
    if (!state || !control_has_dynamic_root(control) ||
        state->vehicle_enabled != control->vehicle_enabled)
        return false;
    if (state->ref.slot != control->body.slot || state->ref.generation != control->body.generation)
        return false;
    const physics_body_t *saved = &state->body;
    return saved->occupied && !saved->trigger && saved->inverse_mass > 0 &&
           saved->generation == control->body.generation &&
           saved->node.slot == control->node.slot &&
           saved->node.generation == control->node.generation;
}

static bool control_is_finite(vec3_t value)
{
    return isfinite(value.x) && isfinite(value.y) && isfinite(value.z);
}
