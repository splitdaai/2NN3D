/* Records the input consumed by fixed simulation steps. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <string.h>

#include "replay_internal.h"

enum { REPLAY_PRESS_BITS = 32 };

_Static_assert((unsigned)INPUT_MAX_ACTIONS <= REPLAY_PRESS_BITS,
               "replay presses use one 32-bit mask");
_Static_assert(sizeof(float) == sizeof(uint32_t) && FLT_RADIX == 2 &&
               FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128, "replay requires binary32 floats");

/* Checks a file's fixed-step input layout. */
static bool replay_is_valid_config(replay_config_t config);

replay_status_t replay_init(replay_t *replay, replay_step_t *storage, size_t capacity,
                            replay_config_t config)
{
    if (replay == NULL || storage == NULL || capacity == 0 || !replay_is_valid_config(config))
        return REPLAY_ERR_ARG;
    *replay = (replay_t){ .steps = storage, .capacity = capacity, .config = config };
    return REPLAY_OK;
}

replay_status_t replay_latch(replay_t *replay, const input_t *input)
{
    if (!replay_is_ready(replay) || input == NULL)
        return REPLAY_ERR_ARG;
    for (uint32_t i = 0; i < replay->config.actions; i++) {
        if (input_is_pressed(input, i))
            replay->pending_presses |= UINT32_C(1) << i;
    }
    return REPLAY_OK;
}

replay_status_t replay_record(replay_t *replay, const input_t *input, replay_look_t look)
{
    if (!replay_is_ready(replay) || input == NULL)
        return REPLAY_ERR_ARG;
    if (replay->count == replay->capacity || replay->count == UINT32_MAX)
        return REPLAY_ERR_CAPACITY;
    replay_step_t step = { .look = look, .pressed = replay->pending_presses };
    for (uint32_t i = 0; i < replay->config.actions; i++)
        step.axes[i] = input_axis(input, i);
    if (!replay_is_valid_step(&step, replay->config.actions))
        return REPLAY_ERR_ARG;
    replay->steps[replay->count++] = step;
    replay->pending_presses = 0;
    return REPLAY_OK;
}

replay_status_t replay_apply(const replay_t *replay, input_t *input, replay_look_t *out_look,
                             size_t index)
{
    if (!replay_is_ready(replay))
        return REPLAY_ERR_ARG;
    uint32_t identity[INPUT_MAX_ACTIONS];
    for (uint32_t i = 0; i < replay->config.actions; i++)
        identity[i] = i;
    replay_output_t out = { .input = input, .look = out_look };
    replay_map_t map = { .actions = identity, .count = replay->config.actions };
    return replay_apply_mapped(replay, out, index, map);
}

replay_status_t replay_apply_mapped(const replay_t *replay, replay_output_t out,
                                    size_t index, replay_map_t map)
{
    if (!replay_is_ready(replay) || !out.input || !out.look || index >= replay->count ||
        !map.actions || map.count != replay->config.actions)
        return REPLAY_ERR_ARG;
    const replay_step_t *step = &replay->steps[index];
    if (!replay_is_valid_step(step, replay->config.actions))
        return REPLAY_ERR_ARG;
    bool seen[INPUT_MAX_ACTIONS] = {false};
    for (size_t i = 0; i < map.count; i++) {
        if (map.actions[i] >= INPUT_MAX_ACTIONS || seen[map.actions[i]])
            return REPLAY_ERR_ARG;
        seen[map.actions[i]] = true;
    }
    input_script_enable(out.input, true);
    for (size_t i = 0; i < INPUT_MAX_ACTIONS; i++) {
        if (!seen[i]) {
            input_script_axis(out.input, i, 0);
            input_script_press(out.input, i, false);
        }
    }
    for (size_t i = 0; i < map.count; i++) {
        input_script_axis(out.input, map.actions[i], step->axes[i]);
        bool pressed = (step->pressed & (UINT32_C(1) << i)) != 0;
        input_script_press(out.input, map.actions[i], pressed);
    }
    *out.look = step->look;
    return REPLAY_OK;
}

bool replay_is_ready(const replay_t *replay)
{
    return replay != NULL && replay->steps != NULL && replay->capacity > 0 &&
           replay->count <= replay->capacity && replay->count <= UINT32_MAX &&
           replay_is_valid_config(replay->config);
}

bool replay_is_valid_step(const replay_step_t *step, uint32_t actions)
{
    assert(step != NULL && actions > 0 && actions <= INPUT_MAX_ACTIONS);
    if (!isfinite(step->look.yaw_rad) || !isfinite(step->look.pitch_rad))
        return false;
    if (actions < REPLAY_PRESS_BITS && (step->pressed >> actions) != 0)
        return false;
    for (uint32_t i = 0; i < actions; i++) {
        if (!isfinite(step->axes[i]))
            return false;
    }
    return true;
}

uint32_t replay_float_bits(float value)
{
    uint32_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static bool replay_is_valid_config(replay_config_t config)
{
    return isfinite(config.step_s) && config.step_s > 0 &&
           config.actions > 0 && config.actions <= INPUT_MAX_ACTIONS;
}
