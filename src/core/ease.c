/* ease.c: curves and closed-form motion toward a fixed target. */

#include <math.h>

#include "nn3d/ease.h"

#define EASE_TURN_RAD 6.28318530717958647693

/* Rows map displacement and velocity to their values at the end of a step. */
typedef struct {
    double xx, xv;
    double vx, vv;
} spring_step_t;

/* Evaluates successive parabolic arcs of decreasing height. */
static float ease_bounce(float t);

/* Fraction of the gap closed during a damper step. */
static double ease_fraction(float half_life_s, float dt_s);

/* Blends in double precision to preserve the endpoints for large inputs. */
static float ease_mix(float value, float target, double fraction);

/* Computes one transition matrix for all axes of the spring. */
static spring_step_t spring_step(double frequency_hz, double ratio, double dt_s);

/* Applies the transition to one component, measuring displacement from target. */
static ease_spring_t spring_axis(spring_step_t step, float value, float velocity, float target);

float ease_eval(ease_kind_t kind, float t)
{
    const float half = 0.5f;
    const float twice = 2.0f;
    const float cubic_scale = 4.0f;
    const double smooth_scale = 3.0;
    const float overshoot = 1.70158f;
    const float elastic_decay = 10.0f;
    const float elastic_period = 0.3f;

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
        return t < half ? twice * t * t : 1 - twice * u * u;
    case EASE_CUBIC_IN:
        return t * t * t;
    case EASE_CUBIC_OUT:
        return 1 - u * u * u;
    case EASE_CUBIC_IN_OUT:
        return t < half ? cubic_scale * t * t * t : 1 - cubic_scale * u * u * u;
    case EASE_SMOOTHSTEP:
        return (float)((double)t * t * (smooth_scale - twice * t));
    case EASE_BACK_OUT:
        return 1 + u * u * (overshoot - (overshoot + 1) * u);
    case EASE_ELASTIC_OUT:
        return 1 - exp2f(-elastic_decay * t) * cosf((float)EASE_TURN_RAD * t / elastic_period);
    case EASE_BOUNCE_OUT:
        return ease_bounce(t);
    case EASE_LINEAR:
    default:
        return t;
    }
}

float ease_damp(float value, float target, float half_life_s, float dt_s)
{
    return ease_mix(value, target, ease_fraction(half_life_s, dt_s));
}

vec3_t ease_damp_vec(vec3_t value, vec3_t target, float half_life_s, float dt_s)
{
    double fraction = ease_fraction(half_life_s, dt_s);
    return vec_make(ease_mix(value.x, target.x, fraction),
                    ease_mix(value.y, target.y, fraction),
                    ease_mix(value.z, target.z, fraction));
}

float ease_damp_angle(float value_rad, float target_rad, float half_life_s, float dt_s)
{
    if (!(dt_s > 0))
        return value_rad;
    double gap = remainder((double)value_rad - target_rad, EASE_TURN_RAD);
    double offset = gap * (1 - ease_fraction(half_life_s, dt_s));
    return (float)remainder(target_rad + offset, EASE_TURN_RAD);
}

ease_spring_t ease_spring(ease_spring_t state, float target, float frequency_hz,
                          float damping_ratio, float dt_s)
{
    spring_step_t step = spring_step(frequency_hz, damping_ratio, dt_s);
    return spring_axis(step, state.value, state.velocity, target);
}

ease_spring_vec_t ease_spring_vec(ease_spring_vec_t state, vec3_t target, float frequency_hz,
                                  float damping_ratio, float dt_s)
{
    spring_step_t step = spring_step(frequency_hz, damping_ratio, dt_s);
    ease_spring_t x = spring_axis(step, state.value.x, state.velocity.x, target.x);
    ease_spring_t y = spring_axis(step, state.value.y, state.velocity.y, target.y);
    ease_spring_t z = spring_axis(step, state.value.z, state.velocity.z, target.z);
    return (ease_spring_vec_t){
        .value = vec_make(x.value, y.value, z.value),
        .velocity = vec_make(x.velocity, y.velocity, z.velocity)
    };
}

ease_spring_t ease_spring_angle(ease_spring_t state, float target_rad, float frequency_hz,
                                float damping_ratio, float dt_s)
{
    if (!(dt_s > 0 && frequency_hz > 0 && damping_ratio >= 0))
        return state;
    state.value = (float)remainder((double)state.value - target_rad, EASE_TURN_RAD);
    state = ease_spring(state, 0, frequency_hz, damping_ratio, dt_s);
    state.value = (float)remainder((double)target_rad + state.value, EASE_TURN_RAD);
    return state;
}

static float ease_bounce(float t)
{
    const float span = 2.75f;
    const float second_end = 2.0f;
    const float third_end = 2.5f;
    const float second_center = 1.5f;
    const float third_center = 2.25f;
    const float last_center = 2.625f;
    const float second_floor = 0.75f;
    const float third_floor = 0.9375f;
    const float last_floor = 0.984375f;

    float x = span * t;
    if (x < 1)
        return x * x;
    if (x < second_end) {
        x -= second_center;
        return x * x + second_floor;
    }
    if (x < third_end) {
        x -= third_center;
        return x * x + third_floor;
    }
    x -= last_center;
    return x * x + last_floor;
}

static double ease_fraction(float half_life_s, float dt_s)
{
    const double ln_two = 0.69314718055994530942;
    if (!(dt_s > 0))
        return 0;
    if (half_life_s <= 0)
        return 1;
    return -expm1(-ln_two * dt_s / half_life_s);
}

static float ease_mix(float value, float target, double fraction)
{
    return (float)((1 - fraction) * value + fraction * target);
}

static spring_step_t spring_step(double frequency_hz, double ratio, double dt_s)
{
    if (!(dt_s > 0 && frequency_hz > 0 && ratio >= 0))
        return (spring_step_t){ .xx = 1, .vv = 1 };

    /* x'' + 2 ratio omega x' + omega^2 x = 0. Double intermediates keep
     * products finite even when a long frame underflows the decay to zero. */
    double omega = EASE_TURN_RAD * frequency_hz;
    double decay = ratio * omega;
    double c;
    double s;
    if (ratio > 1) {
        /* Avoid subtracting nearly equal roots at high damping and avoid
         * growing hyperbolic terms multiplied by a vanishing exponential. */
        double factor = ratio + sqrt(ratio * ratio - 1);
        double slow = omega / factor;
        double fast = omega * factor;
        double tail = exp(-slow * dt_s);
        s = -tail * expm1(-(fast - slow) * dt_s) / (fast - slow);
        return (spring_step_t){
            .xx = tail + slow * s, .xv = s,
            .vx = -omega * omega * s, .vv = exp(-fast * dt_s) - slow * s
        };
    }

    double envelope = exp(-decay * dt_s);
    if (ratio == 1) {
        c = envelope;
        s = envelope * dt_s;
    } else {
        double rate = omega * sqrt(1 - ratio * ratio);
        c = envelope * cos(rate * dt_s);
        s = envelope * sin(rate * dt_s) / rate;
    }
    return (spring_step_t){
        .xx = c + decay * s, .xv = s, .vx = -omega * omega * s, .vv = c - decay * s
    };
}

static ease_spring_t spring_axis(spring_step_t step, float value, float velocity, float target)
{
    double offset = (double)value - target;
    return (ease_spring_t){
        .value = (float)(step.xx * value + (1 - step.xx) * target + step.xv * velocity),
        .velocity = (float)(step.vx * offset + step.vv * velocity)
    };
}
