/* ease.c: curves and closed-form motion toward a fixed target. */

#include <assert.h>
#include <math.h>

#include "nn3d/ease.h"

static const double EASE_TURN_RAD = 6.28318530717958647693;
static const double EASE_HALF = 0.5;
static const double EASE_QUARTER = EASE_HALF * EASE_HALF;
static const double EASE_THIRD = 1.0 / 3.0;
static const double EASE_SMALL_STEP = 1e-4;
static const float EASE_TWICE = 2.0f;
static const float EASE_CUBIC_SCALE = 4.0f;
static const double EASE_SMOOTH_SCALE = 3.0;
static const float EASE_OVERSHOOT = 1.70158f;
static const float EASE_ELASTIC_DECAY = 10.0f;
static const float EASE_ELASTIC_PERIOD = 0.3f;

static const float EASE_BOUNCE_SPAN = 2.75f;
static const float EASE_BOUNCE_THIRD_END = 2.5f;
static const float EASE_BOUNCE_SECOND_CENTER = 1.5f;
static const float EASE_BOUNCE_THIRD_CENTER = 2.25f;
static const float EASE_BOUNCE_LAST_CENTER = 2.625f;
static const float EASE_BOUNCE_SECOND_FLOOR = 0.75f;
static const float EASE_BOUNCE_THIRD_FLOOR = 0.9375f;
static const float EASE_BOUNCE_LAST_FLOOR = 0.984375f;

static const double EASE_LN_TWO = 0.69314718055994530942;

/* Rows map displacement and velocity to their values at the end of a step. */
typedef struct {
    double xx;
    double xv;
    double vx;
    double vv;
    double approach; /* 1 - xx, computed directly for very small displacements. */
} ease_spring_step_t;

typedef struct {
    double keep;
    double approach;
} ease_weights_t;

/* The angular spring also needs the initial signed gap for its velocity. */
typedef struct {
    double angle_rad;
    double gap_rad;
} ease_arc_t;

/* Evaluates successive parabolic arcs of decreasing height. */
static float ease_bounce(float t);

/* Computes the half-life blend weights. */
static ease_weights_t ease_weights(float half_life_s, float dt_s);

/* Blends in double precision to preserve the endpoints for large inputs. */
static float ease_mix(float value, float target, ease_weights_t weights);

/* Blends along the shorter arc without rounding either endpoint to float. */
static ease_arc_t ease_blend_arc(double value_rad, double target_rad, ease_weights_t weights);

/* Keep angular calculations in double precision until the final state is returned. */
static double ease_wrap(double angle);

/* True when this step advances a spring. */
static bool ease_is_spring_active(ease_spring_tuning_t tuning, double dt_s);

/* Computes one transition matrix for all axes of the spring. */
static ease_spring_step_t ease_spring_step(ease_spring_tuning_t tuning, double dt_s);

/* Selects the closed-form solution for the active damping regime. */
static ease_spring_step_t ease_spring_solution(ease_spring_tuning_t tuning,
                                               double omega, double dt_s);

/* Oscillatory solution below critical damping, including free motion. */
static ease_spring_step_t ease_spring_underdamped(ease_spring_tuning_t tuning,
                                                  double omega, double dt_s);

/* Repeated-root solution at critical damping. */
static ease_spring_step_t ease_spring_critical(double omega, double dt_s);

/* Two decaying modes above critical damping. */
static ease_spring_step_t ease_spring_overdamped(ease_spring_tuning_t tuning,
                                                 double omega, double dt_s);

/* Applies the transition to one component, measuring displacement from target. */
static ease_spring_t ease_spring_axis(ease_spring_step_t step, float value, float velocity,
                                      float target);

float ease_eval(ease_kind_t kind, float t)
{
    if (isnan(t))
        return t;
    if (t <= 0)
        return 0;
    if (t >= 1)
        return 1;
    float u = 1 - t;
    switch (kind) {
    case EASE_QUAD_IN:
        return t * t;
    case EASE_QUAD_OUT:
        return 1 - u * u;
    case EASE_QUAD_IN_OUT:
        return t < EASE_HALF ? EASE_TWICE * t * t : 1 - EASE_TWICE * u * u;
    case EASE_CUBIC_IN:
        return t * t * t;
    case EASE_CUBIC_OUT:
        return 1 - u * u * u;
    case EASE_CUBIC_IN_OUT:
        return t < EASE_HALF ? EASE_CUBIC_SCALE * t * t * t : 1 - EASE_CUBIC_SCALE * u * u * u;
    case EASE_SMOOTHSTEP:
        return (float)((double)t * t * (EASE_SMOOTH_SCALE - EASE_TWICE * t));
    case EASE_BACK_OUT:
        return 1 + u * u * (EASE_OVERSHOOT - (EASE_OVERSHOOT + 1) * u);
    case EASE_ELASTIC_OUT:
        return 1 - exp2f(-EASE_ELASTIC_DECAY * t)
                 * cosf((float)EASE_TURN_RAD * t / EASE_ELASTIC_PERIOD);
    case EASE_BOUNCE_OUT:
        return ease_bounce(t);
    case EASE_LINEAR:
    default:
        return t;
    }
}

float ease_damp(float value, float target, float half_life_s, float dt_s)
{
    return ease_mix(value, target, ease_weights(half_life_s, dt_s));
}

vec3_t ease_damp_vec(vec3_t value, vec3_t target, float half_life_s, float dt_s)
{
    ease_weights_t weights = ease_weights(half_life_s, dt_s);
    return vec_make(ease_mix(value.x, target.x, weights),
                    ease_mix(value.y, target.y, weights),
                    ease_mix(value.z, target.z, weights));
}

ease_spring_t ease_spring(ease_spring_t state, float target,
                          ease_spring_tuning_t tuning, float dt_s)
{
    ease_spring_step_t step = ease_spring_step(tuning, dt_s);
    return ease_spring_axis(step, state.value, state.velocity, target);
}

ease_spring_vec_t ease_spring_vec(ease_spring_vec_t state, vec3_t target,
                                  ease_spring_tuning_t tuning, float dt_s)
{
    ease_spring_step_t step = ease_spring_step(tuning, dt_s);
    ease_spring_t x = ease_spring_axis(step, state.value.x, state.velocity.x, target.x);
    ease_spring_t y = ease_spring_axis(step, state.value.y, state.velocity.y, target.y);
    ease_spring_t z = ease_spring_axis(step, state.value.z, state.velocity.z, target.z);
    return (ease_spring_vec_t){
        .value = vec_make(x.value, y.value, z.value),
        .velocity = vec_make(x.velocity, y.velocity, z.velocity)
    };
}

float ease_damp_angle(float value_rad, float target_rad, float half_life_s, float dt_s)
{
    if (!(dt_s > 0))
        return value_rad;
    ease_weights_t weights = ease_weights(half_life_s, dt_s);
    ease_arc_t arc = ease_blend_arc(value_rad, target_rad, weights);
    return (float)ease_wrap(arc.angle_rad);
}

ease_spring_t ease_spring_angle(ease_spring_t state, float target_rad,
                                ease_spring_tuning_t tuning, float dt_s)
{
    if (!ease_is_spring_active(tuning, dt_s))
        return state;
    ease_spring_step_t step = ease_spring_step(tuning, dt_s);
    ease_weights_t weights = { .keep = step.xx, .approach = step.approach };
    ease_arc_t arc = ease_blend_arc(state.value, target_rad, weights);
    return (ease_spring_t){
        .value = (float)ease_wrap(arc.angle_rad + step.xv * state.velocity),
        .velocity = (float)(step.vx * arc.gap_rad + step.vv * state.velocity)
    };
}

static float ease_bounce(float t)
{
    assert(t > 0 && t < 1);
    float x = EASE_BOUNCE_SPAN * t;
    if (x < 1)
        return x * x;
    if (x < EASE_TWICE) {
        x -= EASE_BOUNCE_SECOND_CENTER;
        return x * x + EASE_BOUNCE_SECOND_FLOOR;
    }
    if (x < EASE_BOUNCE_THIRD_END) {
        x -= EASE_BOUNCE_THIRD_CENTER;
        return x * x + EASE_BOUNCE_THIRD_FLOOR;
    }
    x -= EASE_BOUNCE_LAST_CENTER;
    return x * x + EASE_BOUNCE_LAST_FLOOR;
}

static ease_weights_t ease_weights(float half_life_s, float dt_s)
{
    if (!(dt_s > 0))
        return (ease_weights_t){ .keep = 1 };
    if (half_life_s <= 0)
        return (ease_weights_t){ .approach = 1 };
    /* Compute the smaller weight directly. Subtracting it from one can lose all
     * of its bits, even when multiplying it by the input would be significant. */
    if (dt_s >= half_life_s) {
        double keep = exp2(-(double)dt_s / half_life_s);
        return (ease_weights_t){ .keep = keep, .approach = 1 - keep };
    }
    double approach = -expm1(-EASE_LN_TWO * dt_s / half_life_s);
    return (ease_weights_t){ .keep = 1 - approach, .approach = approach };
}

static float ease_mix(float value, float target, ease_weights_t weights)
{
    return (float)(weights.keep * value + weights.approach * target);
}

static ease_arc_t ease_blend_arc(double value_rad, double target_rad, ease_weights_t weights)
{
    double value = ease_wrap(value_rad);
    double target = ease_wrap(target_rad);
    double gap = ease_wrap(value - target);
    double angle = weights.keep < weights.approach
                 ? target + gap * weights.keep
                 : value - gap * weights.approach;
    return (ease_arc_t){ .angle_rad = angle, .gap_rad = gap };
}

static double ease_wrap(double angle)
{
    const double half_turn = EASE_TURN_RAD * EASE_HALF;
    if (fabs(angle) <= half_turn)
        return angle;
    if (fabs(angle) <= EASE_TURN_RAD)
        return angle - copysign(EASE_TURN_RAD, angle);
    /* Let libm reduce large arguments rather than dividing by a rounded turn. */
    return atan2(sin(angle), cos(angle));
}

static bool ease_is_spring_active(ease_spring_tuning_t tuning, double dt_s)
{
    return dt_s > 0 && tuning.frequency_hz > 0 && tuning.damping_ratio >= 0;
}

static ease_spring_step_t ease_spring_step(ease_spring_tuning_t tuning, double dt_s)
{
    if (!ease_is_spring_active(tuning, dt_s))
        return (ease_spring_step_t){ .xx = 1, .vv = 1 };

    double omega = EASE_TURN_RAD * tuning.frequency_hz;
    ease_spring_step_t step = ease_spring_solution(tuning, omega, dt_s);
    /* Near rest, 1 - xx can lose every bit. The first two nonzero Taylor terms
     * have relative error below float precision when both products are small. */
    double phase = omega * dt_s;
    double decay = tuning.damping_ratio * omega * dt_s;
    if (phase < EASE_SMALL_STEP && decay < EASE_SMALL_STEP)
        step.approach = phase * phase * (EASE_HALF - EASE_THIRD * decay);
    return step;
}

static ease_spring_step_t ease_spring_solution(ease_spring_tuning_t tuning,
                                               double omega, double dt_s)
{
    assert(ease_is_spring_active(tuning, dt_s));
    if (tuning.damping_ratio < 1)
        return ease_spring_underdamped(tuning, omega, dt_s);
    if (tuning.damping_ratio > 1)
        return ease_spring_overdamped(tuning, omega, dt_s);
    return ease_spring_critical(omega, dt_s);
}

static ease_spring_step_t ease_spring_underdamped(ease_spring_tuning_t tuning,
                                                  double omega, double dt_s)
{
    assert(tuning.damping_ratio >= 0 && tuning.damping_ratio < 1);
    assert(omega > 0 && dt_s > 0);
    double ratio = tuning.damping_ratio;
    double decay = ratio * omega;
    double envelope = exp(-decay * dt_s);
    double factor = sqrt(1 - ratio * ratio);
    double turns = tuning.frequency_hz * dt_s;
    double phase = turns * factor;
    /* Float inputs give an exact turn count in double. For long, lightly
     * damped steps reduce it first, then subtract the small frequency shift
     * using 1 - factor = ratio^2 / (1 + factor). */
    if (turns >= EASE_HALF && ratio < EASE_HALF)
        phase = remainder(turns, 1) - turns * ratio * ratio / (1 + factor);
    double angle = EASE_TURN_RAD * phase;
    double c = fabs(phase) == EASE_QUARTER ? 0 : envelope * cos(angle);
    double s = fabs(phase) == EASE_HALF ? 0 : envelope * sin(angle) / (omega * factor);
    double xx = c + decay * s;
    return (ease_spring_step_t){
        .xx = xx, .xv = s, .vx = -omega * omega * s, .vv = c - decay * s,
        .approach = 1 - xx
    };
}

static ease_spring_step_t ease_spring_critical(double omega, double dt_s)
{
    assert(omega > 0 && dt_s > 0);
    double envelope = exp(-omega * dt_s);
    double s = envelope * dt_s;
    double xx = envelope + omega * s;
    return (ease_spring_step_t){
        .xx = xx, .xv = s, .vx = -omega * omega * s, .vv = envelope - omega * s,
        .approach = 1 - xx
    };
}

static ease_spring_step_t ease_spring_overdamped(ease_spring_tuning_t tuning,
                                                 double omega, double dt_s)
{
    assert(tuning.damping_ratio > 1);
    assert(omega > 0 && dt_s > 0);
    /* Avoid subtracting nearly equal roots at high damping and avoid
     * growing hyperbolic terms multiplied by a vanishing exponential. */
    double ratio = tuning.damping_ratio;
    double factor = ratio + sqrt(ratio * ratio - 1);
    double slow = omega / factor;
    double fast = omega * factor;
    double tail = exp(-slow * dt_s);
    double s = -tail * expm1(-(fast - slow) * dt_s) / (fast - slow);
    return (ease_spring_step_t){
        .xx = tail + slow * s, .xv = s,
        .vx = -omega * omega * s, .vv = exp(-fast * dt_s) - slow * s,
        .approach = -expm1(-slow * dt_s) - slow * s
    };
}

static ease_spring_t ease_spring_axis(ease_spring_step_t step, float value, float velocity,
                                      float target)
{
    double offset = (double)value - target;
    return (ease_spring_t){
        .value = (float)(step.xx * value + step.approach * target + step.xv * velocity),
        .velocity = (float)(step.vx * offset + step.vv * velocity)
    };
}
