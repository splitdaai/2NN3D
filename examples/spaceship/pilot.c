#include "pilot.h"

#include "nn3d/physics.h"

#include <assert.h>
#include <math.h>

static const float PILOT_TURN_RAD = 6.2831853f;
static const float PILOT_CRUISE_MPS = 44;
static const float PILOT_BOOST_MPS = 100;
static const float PILOT_REVERSE_MPS = 17;
static const float PILOT_MAX_FRAME_S = 0.1f;
static const float PILOT_MOUSE_RAD_PER_PX = 0.004f;
static const float PILOT_YAW_RAD_PER_S = 1.55f;
static const float PILOT_PITCH_RAD_PER_S = 1.1f;
static const float PILOT_PITCH_CAP_RAD = 1.08f;
static const float PILOT_BANK_RAD = 0.58f;
static const float PILOT_BANK_RESPONSE = 12;
static const float PILOT_LIFT_MPS = 19;
static const float PILOT_LIFT_ACCEL = 95;
static const float PILOT_DRIVE_ACCEL = 52;
static const float PILOT_BOOST_ACCEL = 98;
static const float PILOT_BRAKE_ACCEL = 108;
static const float PILOT_BACK_ACCEL = 35;
static const float PILOT_COAST_ACCEL = 12;
static const float PILOT_COAST_DRAG = 0.5f;
static const physics_volume_t PILOT_VOLUME = {
    .horizontal = {-SPACESHIP_EDGE_M, SPACESHIP_EDGE_M, -SPACESHIP_EDGE_M, SPACESHIP_EDGE_M},
    .min_y = SPACESHIP_LOW_M, .max_y = SPACESHIP_HIGH_M, .restitution = 0.4f
};

typedef struct {
    float turn;
    float tilt;
    float mouse_yaw;
    float mouse_pitch;
    float lift;
    float bank;
    float target_mps;
    bool brake;
    bool drive;
} pilot_command_t;

/* A unit direction from the pilot angles. */
static vec3_t pilot_forward(const spaceship_pilot_t *pilot);

/* Converts a frame of keyboard, mouse and controller input to a flight command. */
static pilot_command_t pilot_command(spaceship_pilot_t *pilot, const input_t *input,
                                    spaceship_axes_t axes, float elapsed_s);

/* Select target and acceleration for thrust, reverse, braking or coasting. */
static void pilot_throttle(spaceship_pilot_t *pilot, pilot_command_t *command,
                           const bool *keys, spaceship_axes_t axes);

/* Advance one substep and check the swept path against the next gate. */
static bool pilot_integrate(spaceship_pilot_t *pilot, const vec3_t *gates,
                            pilot_command_t command, float step_s);

/* The brake and coast accelerations can change during a substep series. */
static float pilot_acceleration(const spaceship_pilot_t *pilot, pilot_command_t command);

/* Take at most delta towards goal, independent of direction. */
static float pilot_approach(float current, float goal, float delta);

/* Count at most the next gate, including crossings between sampled positions. */
static void pilot_cross_gate(spaceship_pilot_t *pilot, vec3_t from, const vec3_t *gates,
                             float step_s);

/* Keep flight within the course boundaries and reflect outbound motion. */
static bool pilot_rebound(spaceship_pilot_t *pilot);

void spaceship_pilot_reset(spaceship_pilot_t *pilot)
{
    static const vec3_t launch = {0, 60, 0};
    assert(pilot);
    *pilot = (spaceship_pilot_t){.position = launch, .wide = true};
}

bool spaceship_pilot_step(spaceship_pilot_t *pilot, spaceship_controls_t controls,
                          const vec3_t gates[SPACESHIP_GATE_COUNT], float elapsed_s)
{
    const input_t *input = controls.input;
    assert(pilot && input && gates && isfinite(elapsed_s));
    if (input->pressed[INPUT_KEY_R] || input->pressed[INPUT_PAD_EAST]) {
        spaceship_pilot_reset(pilot);
        return true;
    }
    if (input->pressed[INPUT_KEY_C] || input->pressed[INPUT_PAD_WEST])
        pilot->wide = !pilot->wide;
    float dt = vec_clampf(elapsed_s, 0, PILOT_MAX_FRAME_S);
    pilot_command_t command = pilot_command(pilot, input, controls.axes, dt);
    size_t steps = (size_t)ceilf(dt * (float)SPACESHIP_PILOT_HZ);
    if (steps == 0)
        steps = 1;
    command.mouse_yaw /= (float)steps;
    command.mouse_pitch /= (float)steps;
    for (size_t step = 0; step < steps; ++step) {
        if (!pilot_integrate(pilot, gates, command, dt / (float)steps))
            return false;
    }
    pilot->yaw_rad = remainderf(pilot->yaw_rad, PILOT_TURN_RAD);
    return true;
}

static vec3_t pilot_forward(const spaceship_pilot_t *pilot)
{
    assert(pilot);
    float horizontal = cosf(pilot->pitch_rad);
    return vec_make(sinf(pilot->yaw_rad) * horizontal, sinf(pilot->pitch_rad),
                    -cosf(pilot->yaw_rad) * horizontal);
}

static pilot_command_t pilot_command(spaceship_pilot_t *pilot, const input_t *input,
                                    spaceship_axes_t axes, float elapsed_s)
{
    static const float min_bank_s = 0.005f;
    static const float bank_input_scale = 1.6f;
    static const size_t secondary_mouse = INPUT_MOUSE_BUTTONS - 1;

    assert(pilot && input);
    const bool *keys = input->held;
    pilot_command_t command = {0};
    float turn = (float)(keys[INPUT_KEY_D] || keys[INPUT_KEY_RIGHT]) -
                 (float)(keys[INPUT_KEY_A] || keys[INPUT_KEY_LEFT]);
    float tilt = (float)keys[INPUT_KEY_UP] - (float)keys[INPUT_KEY_DOWN];
    command.turn = vec_clampf(turn + axes.turn, -1, 1);
    command.tilt = vec_clampf(tilt + axes.tilt, -1, 1);
    command.lift = (float)(keys[INPUT_KEY_SPACE] || keys[INPUT_PAD_RIGHT_SHOULDER]) -
                   (float)(keys[INPUT_KEY_Q] || keys[INPUT_KEY_LCTRL] ||
                           keys[INPUT_KEY_RCTRL] || keys[INPUT_PAD_LEFT_SHOULDER]);
    if (input->mouse_held[0] || input->mouse_held[secondary_mouse]) {
        command.mouse_yaw = input->delta_x * PILOT_MOUSE_RAD_PER_PX;
        command.mouse_pitch = -input->delta_y * PILOT_MOUSE_RAD_PER_PX;
    }
    float mouse_bank = command.mouse_yaw / fmaxf(min_bank_s, elapsed_s * bank_input_scale);
    command.bank = -PILOT_BANK_RAD * vec_clampf(command.turn + mouse_bank, -1, 1);
    pilot_throttle(pilot, &command, keys, axes);
    return command;
}

static void pilot_throttle(spaceship_pilot_t *pilot, pilot_command_t *command,
                           const bool *keys, spaceship_axes_t axes)
{
    assert(pilot && command && keys);
    bool boost = keys[INPUT_KEY_LSHIFT] || keys[INPUT_KEY_RSHIFT] || keys[INPUT_PAD_SOUTH];
    bool reverse = keys[INPUT_KEY_S] || axes.brake;
    command->brake = reverse || (!boost && axes.thrust < 0);
    float throttle = keys[INPUT_KEY_W] || boost ? 1 : fmaxf(0, axes.thrust);
    pilot->boost = boost && !command->brake;
    command->drive = throttle > 0;
    if (command->brake) {
        if (!command->drive)
            command->target_mps = reverse ? -PILOT_REVERSE_MPS : axes.thrust * PILOT_REVERSE_MPS;
    } else {
        command->target_mps = pilot->boost ? PILOT_BOOST_MPS : PILOT_CRUISE_MPS * throttle;
    }
}

static bool pilot_integrate(spaceship_pilot_t *pilot, const vec3_t *gates,
                            pilot_command_t command, float step_s)
{
    assert(pilot && gates);
    pilot->yaw_rad += command.turn * PILOT_YAW_RAD_PER_S * step_s + command.mouse_yaw;
    pilot->pitch_rad += command.tilt * PILOT_PITCH_RAD_PER_S * step_s + command.mouse_pitch;
    pilot->pitch_rad = vec_clampf(pilot->pitch_rad, -PILOT_PITCH_CAP_RAD, PILOT_PITCH_CAP_RAD);
    pilot->roll_rad += (command.bank - pilot->roll_rad) * (PILOT_BANK_RESPONSE * step_s);
    pilot->vertical_mps = pilot_approach(pilot->vertical_mps, command.lift * PILOT_LIFT_MPS,
                                         step_s * PILOT_LIFT_ACCEL);
    float accel = pilot_acceleration(pilot, command);
    pilot->speed_mps = pilot_approach(pilot->speed_mps, command.target_mps, accel * step_s);
    vec3_t from = pilot->position;
    pilot->position = vec_add(from, vec_scale(pilot_forward(pilot), pilot->speed_mps * step_s));
    pilot->position.y += pilot->vertical_mps * step_s;
    pilot_cross_gate(pilot, from, gates, step_s);
    if (!pilot_rebound(pilot))
        return false;
    pilot->elapsed_s += step_s;
    return true;
}

static float pilot_acceleration(const spaceship_pilot_t *pilot, pilot_command_t command)
{
    assert(pilot);
    if (command.brake)
        return pilot->speed_mps > 0 ? PILOT_BRAKE_ACCEL : PILOT_BACK_ACCEL;
    if (pilot->boost)
        return PILOT_BOOST_ACCEL;
    if (command.drive)
        return PILOT_DRIVE_ACCEL;
    return PILOT_COAST_ACCEL + fabsf(pilot->speed_mps) * PILOT_COAST_DRAG;
}

static float pilot_approach(float current, float goal, float delta)
{
    return current + vec_clampf(goal - current, -delta, delta);
}

static void pilot_cross_gate(spaceship_pilot_t *pilot, vec3_t from, const vec3_t *gates,
                             float step_s)
{
    assert(pilot && gates);
    if (pilot->gate >= SPACESHIP_GATE_COUNT)
        return;
    vec3_t center = gates[pilot->gate];
    float dz = pilot->position.z - from.z;
    if (dz == 0)
        return;
    float portion = (center.z - from.z) / dz;
    if (portion <= 0 || portion > 1)
        return;
    float dx = from.x + portion * (pilot->position.x - from.x) - center.x;
    float dy = from.y + portion * (pilot->position.y - from.y) - center.y;
    if (dx * dx + dy * dy > SPACESHIP_GATE_RADIUS_M * SPACESHIP_GATE_RADIUS_M)
        return;
    ++pilot->gate;
    if (pilot->gate == SPACESHIP_GATE_COUNT)
        pilot->finish_s = pilot->elapsed_s + portion * step_s;
}

static bool pilot_rebound(spaceship_pilot_t *pilot)
{
    /* Pilot yaw turns right. The engine measures yaw to the left. */
    physics_kinematic_t motion = {
        .position = pilot->position, .yaw_rad = -pilot->yaw_rad, .pitch_rad = pilot->pitch_rad,
        .speed_mps = pilot->speed_mps, .vertical_mps = pilot->vertical_mps
    };
    if (physics_rebound(&motion, &PILOT_VOLUME) != PHYSICS_OK)
        return false;
    pilot->position = motion.position;
    pilot->yaw_rad = -motion.yaw_rad;
    pilot->pitch_rad = motion.pitch_rad;
    pilot->vertical_mps = motion.vertical_mps;
    return true;
}
