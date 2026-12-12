/* test_ease.c: timing, spring state and short-arc motion without a display. */

#include <float.h>
#include <math.h>
#include <stddef.h>

#include "nn3d/ease.h"
#include "test.h"

enum { EASE_TEST_SAMPLES = 1024 };

static const float EASE_TEST_DAMP_EPS = 1e-5f;
static const float EASE_TEST_SPRING_EPS = 1e-4f;
static const float EASE_TEST_STEP_S = 0.0166666666666667f; /* 60 Hz */
static const float EASE_TEST_HALF_LIFE_S = 0.1f;
static const ease_spring_tuning_t EASE_TEST_CRITICAL = {
    .frequency_hz = 2, .damping_ratio = 1
};
static const ease_spring_tuning_t EASE_TEST_UNDERDAMPED = {
    .frequency_hz = 2, .damping_ratio = 0.5f
};
static const ease_spring_tuning_t EASE_TEST_FREE_SPRING = {
    .frequency_hz = 2, .damping_ratio = 0
};

/* Sample every curve, including both sides of the input interval. */
static void test_ease_curves(void);

/* Verify one curve against its expected quarter point and shape. */
static void test_ease_curve(ease_kind_t kind, float quarter);

/* Check the half-life and composition of scalar and vector damping. */
static void test_ease_damping(void);

/* Compare a whole step to two half steps with nonzero initial velocity. */
static void test_ease_steps(float ratio);

/* Check frequency units, critical damping and overshoot from rest. */
static void test_ease_response(void);

/* Exact component comparisons reject NaN in a preserved spring state. */
static bool test_ease_is_same_vector(vec3_t a, vec3_t b);

/* Inactive springs preserve every component, including unwrapped angles. */
static void test_ease_inactive(void);

/* Test the first nonzero displacement and phase after many complete periods. */
static void test_ease_limits(void);

/* Both directions across the zero angle must take the short arc. */
static void test_ease_angles(void);

void test_ease_run(void)
{
    const float ratios[] = {0, 0.5f, 0.999999f, 1, 1.000001f, 2, 10000};
    test_ease_curves();
    test_ease_damping();
    for (size_t i = 0; i < sizeof(ratios) / sizeof(ratios[0]); i++)
        test_ease_steps(ratios[i]);
    test_ease_response();
    test_ease_inactive();
    test_ease_limits();
    test_ease_angles();
}

static void test_ease_curves(void)
{
    const float quarter[EASE_COUNT] = {
        0.25f, 0.0625f, 0.4375f, 0.125f, 0.015625f, 0.578125f, 0.0625f,
        0.15625f, 0.8174097f, 0.9116117f, 0.47265625f
    };
    for (size_t idx = 0; idx < EASE_COUNT; idx++)
        test_ease_curve((ease_kind_t)idx, quarter[idx]);
}

static void test_ease_curve(ease_kind_t kind, float quarter)
{
    test_check(ease_eval(kind, -1) == 0 && ease_eval(kind, 0) == 0, "curve start");
    test_check(ease_eval(kind, 1) == 1 && ease_eval(kind, 2) == 1, "curve end");
    test_check(isnan(ease_eval(kind, NAN)), "curve preserves NaN");
    test_check(fabsf(ease_eval(kind, 0.25f) - quarter) < EASE_TEST_DAMP_EPS, "curve at quarter");
    bool overshot = false;
    bool decreased = false;
    float previous = 0;
    for (size_t idx = 1; idx <= EASE_TEST_SAMPLES; idx++) {
        float sample = ease_eval(kind, (float)idx / (float)EASE_TEST_SAMPLES);
        test_check(isfinite(sample), "finite curve");
        decreased |= sample < previous;
        overshot |= sample > 1;
        previous = sample;
    }
    bool can_overshoot = kind == EASE_BACK_OUT || kind == EASE_ELASTIC_OUT;
    test_check(decreased == (can_overshoot || kind == EASE_BOUNCE_OUT), "curve monotonicity");
    test_check(overshot == can_overshoot, "curve overshoot");
}

static void test_ease_damping(void)
{
    float half = ease_damp(-2, 8, EASE_TEST_HALF_LIFE_S, EASE_TEST_STEP_S);
    float split = ease_damp(half, 8, EASE_TEST_HALF_LIFE_S, EASE_TEST_STEP_S);
    float full_step_s = EASE_TEST_STEP_S + EASE_TEST_STEP_S;
    float full = ease_damp(-2, 8, EASE_TEST_HALF_LIFE_S, full_step_s);
    test_check(fabsf(full - split) < EASE_TEST_DAMP_EPS, "damping split step");
    test_check(ease_damp(-2, 8, EASE_TEST_HALF_LIFE_S, EASE_TEST_HALF_LIFE_S) == 3,
               "half the distance");
    test_check(ease_damp(-2, 8, 0, EASE_TEST_STEP_S) == 8, "instant damping");
    test_check(ease_damp(-2, 8, 0, 0) == -2, "zero time leaves value alone");
    test_check(ease_damp(-FLT_MAX, 8, EASE_TEST_HALF_LIFE_S, FLT_MAX) == 8, "long damper step");

    /* After 60 half-lives the residual is representable even if 1 - 2^-60 rounds to 1. */
    float large = ldexpf(1, 60);
    float first = ease_damp(large, 0, 1, 30);
    float tail = ease_damp(large, 0, 1, 60);
    test_check(fabsf(tail - 1) < EASE_TEST_DAMP_EPS &&
               fabsf(tail - ease_damp(first, 0, 1, 30)) < EASE_TEST_DAMP_EPS,
               "long split step retains the residual");
    float tiny = ldexpf(1, -60);
    test_check(ease_damp(0, 1, 1, tiny) > 0 && ease_damp_angle(0, 1, 1, tiny) > 0,
               "tiny steps retain the first movement");

    vec3_t start = vec_make(-2, 3, 1);
    vec3_t target = vec_make(8, -1, 1);
    vec3_t middle = ease_damp_vec(start, target, EASE_TEST_HALF_LIFE_S, EASE_TEST_STEP_S);
    vec3_t end = ease_damp_vec(middle, target, EASE_TEST_HALF_LIFE_S, EASE_TEST_STEP_S);
    vec3_t once = ease_damp_vec(start, target, EASE_TEST_HALF_LIFE_S, full_step_s);
    test_check(vec_near(end, once, EASE_TEST_DAMP_EPS) && fabsf(end.x - full) < EASE_TEST_DAMP_EPS,
               "vector damping split step");
}

static void test_ease_steps(float ratio)
{
    ease_spring_tuning_t tuning = { .frequency_hz = 2, .damping_ratio = ratio };
    ease_spring_t start = { .value = -2, .velocity = 3 };
    ease_spring_t half = ease_spring(start, 1, tuning, EASE_TEST_STEP_S);
    ease_spring_t split = ease_spring(half, 1, tuning, EASE_TEST_STEP_S);
    ease_spring_t full = ease_spring(start, 1, tuning, EASE_TEST_STEP_S + EASE_TEST_STEP_S);
    test_check(fabsf(split.value - full.value) < EASE_TEST_SPRING_EPS, "spring split position");
    test_check(fabsf(split.velocity - full.velocity) < EASE_TEST_SPRING_EPS,
               "spring split velocity");

    ease_spring_vec_t initial = { .value = {-2, 2, 1}, .velocity = {3, -3, 0} };
    vec3_t goal = vec_make(1, -1, 1);
    ease_spring_vec_t mid = ease_spring_vec(initial, goal, tuning, EASE_TEST_STEP_S);
    ease_spring_vec_t end = ease_spring_vec(mid, goal, tuning, EASE_TEST_STEP_S);
    vec3_t value = vec_make(full.value, -full.value, 1);
    vec3_t velocity = vec_make(full.velocity, -full.velocity, 0);
    test_check(vec_near(end.value, value, EASE_TEST_SPRING_EPS),
               "vector spring split position");
    test_check(vec_near(end.velocity, velocity, EASE_TEST_SPRING_EPS),
               "vector spring split velocity");
    if (ratio > 0) {
        ease_spring_t settled = ease_spring(start, 1, tuning, FLT_MAX);
        test_check(settled.value == 1 && settled.velocity == 0, "long spring step");
    }
}

static void test_ease_response(void)
{
    ease_spring_t critical = {0};
    ease_spring_t bouncy = {0};
    bool overshot = false;
    for (size_t i = 0; i < EASE_TEST_SAMPLES; i++) {
        critical = ease_spring(critical, 1, EASE_TEST_CRITICAL, EASE_TEST_STEP_S);
        bouncy = ease_spring(bouncy, 1, EASE_TEST_UNDERDAMPED, EASE_TEST_STEP_S);
        test_check(critical.value <= 1, "critical spring stays below target");
        overshot |= bouncy.value > 1;
    }
    test_check(fabsf(critical.value - 1) < EASE_TEST_SPRING_EPS, "critical spring settles");
    test_check(overshot, "underdamped spring overshoots");

    ease_spring_t start = { .value = 1 };
    float half_period_s = 0.5f / EASE_TEST_FREE_SPRING.frequency_hz;
    ease_spring_t opposite = ease_spring(start, 0, EASE_TEST_FREE_SPRING, half_period_s);
    test_check(fabsf(opposite.value + 1) < EASE_TEST_SPRING_EPS &&
               fabsf(opposite.velocity) < EASE_TEST_SPRING_EPS, "free spring half period");
    ease_spring_t paused = ease_spring(opposite, 1, EASE_TEST_CRITICAL, 0);
    test_check(paused.value == opposite.value && paused.velocity == opposite.velocity,
               "zero time preserves spring state");
}

static bool test_ease_is_same_vector(vec3_t a, vec3_t b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

static void test_ease_inactive(void)
{
    const ease_spring_tuning_t inactive[] = {
        { .frequency_hz = 0, .damping_ratio = 1 },
        { .frequency_hz = -1, .damping_ratio = 1 },
        { .frequency_hz = 1, .damping_ratio = -1 }
    };
    ease_spring_t start = { .value = 7, .velocity = -2 };
    ease_spring_vec_t initial = { .value = {1, 2, 3}, .velocity = {-3, 2, -1} };
    for (size_t i = 0; i < sizeof(inactive) / sizeof(inactive[0]); i++) {
        ease_spring_t scalar = ease_spring(start, 0, inactive[i], EASE_TEST_STEP_S);
        ease_spring_t angle = ease_spring_angle(start, 0, inactive[i], EASE_TEST_STEP_S);
        ease_spring_vec_t vector = ease_spring_vec(initial, vec_zero(), inactive[i],
                                                  EASE_TEST_STEP_S);
        test_check(scalar.value == start.value && scalar.velocity == start.velocity,
                   "inactive scalar spring");
        test_check(angle.value == start.value && angle.velocity == start.velocity,
                   "inactive angular spring skips wrapping");
        test_check(test_ease_is_same_vector(vector.value, initial.value) &&
                   test_ease_is_same_vector(vector.velocity, initial.velocity),
                   "inactive vector spring");
    }
}

static void test_ease_limits(void)
{
    const float tiny = 1e-9f;
    const float ratios[] = {0, 0.5f, 1, 2};
    for (size_t i = 0; i < sizeof(ratios) / sizeof(ratios[0]); ++i) {
        ease_spring_tuning_t tuning = { .frequency_hz = 1, .damping_ratio = ratios[i] };
        ease_spring_t first = ease_spring((ease_spring_t){0}, 1, tuning, tiny);
        /* From rest, displacement starts at half the acceleration times dt squared. */
        test_check(fabsf(first.value - 1.97392088e-17f) < 1e-22f,
                   "spring retains its initial movement");
    }
    const ease_spring_tuning_t heavy = { .frequency_hz = 1, .damping_ratio = 1e18f };
    ease_spring_t slow = ease_spring((ease_spring_t){0}, 1, heavy, EASE_TEST_STEP_S);
    test_check(fabsf(slow.value - 5.23598776e-20f) < 1e-25f,
               "overdamped spring retains the slow mode");
    ease_spring_t start = {.value = 1, .velocity = 3};
    ease_spring_t end = ease_spring(start, 0, EASE_TEST_FREE_SPRING, FLT_MAX);
    test_check(end.value == start.value && end.velocity == start.velocity,
               "a free spring returns to its state after whole periods");
    const ease_spring_tuning_t one_hz = { .frequency_hz = 1, .damping_ratio = 0 };
    ease_spring_t large = {.value = 1e12f};
    test_check(ease_spring(large, 0, one_hz, 0.25f).value == 0 &&
               ease_spring(large, 0, one_hz, 0.5f).velocity == 0,
               "a free spring has exact zero crossings at quarter periods");
    /* Two Hz for 2^45 seconds at ratio 2^-49 gives a decay exponent of -pi/4. */
    ease_spring_tuning_t light = { .frequency_hz = 2, .damping_ratio = ldexpf(1, -49) };
    end = ease_spring(start, 0, light, ldexpf(1, 45));
    test_check(fabsf(end.value - 0.45593813f) < EASE_TEST_DAMP_EPS &&
               fabsf(end.velocity - 1.36781438f) < EASE_TEST_DAMP_EPS,
               "near-free motion retains its phase after a long pause");
}

static void test_ease_angles(void)
{
    const float radians = 0.01745329252f;
    float a = 350 * radians;
    float b = 10 * radians;
    float damped = ease_damp_angle(a, b, EASE_TEST_HALF_LIFE_S, EASE_TEST_HALF_LIFE_S);
    float back = ease_damp_angle(b, a, EASE_TEST_HALF_LIFE_S, EASE_TEST_HALF_LIFE_S);
    test_check(fabsf(damped) < EASE_TEST_DAMP_EPS, "angle damps through zero");
    test_check(fabsf(back) < EASE_TEST_DAMP_EPS, "angle damps back through zero");
    ease_spring_t forward = { .value = a };
    ease_spring_t reverse = { .value = b };
    forward = ease_spring_angle(forward, b, EASE_TEST_CRITICAL, EASE_TEST_STEP_S);
    reverse = ease_spring_angle(reverse, a, EASE_TEST_CRITICAL, EASE_TEST_STEP_S);
    test_check(forward.velocity > 0 && forward.value > -b && forward.value < 0,
               "angle spring approaches zero from below");
    test_check(reverse.velocity < 0 && reverse.value < b && reverse.value > 0,
               "angle spring approaches zero from above");
    forward = ease_spring_angle(forward, b, EASE_TEST_CRITICAL, FLT_MAX);
    test_check(forward.value == b && forward.velocity == 0, "angle spring settles");

    /* Just inside half a turn. Rounding the gap to float would flip the next step. */
    const ease_spring_t near = {.value = -0.14159265f};
    const float tiny = 1e-6f;
    const ease_spring_tuning_t tuning = { .frequency_hz = 1, .damping_ratio = 1 };
    ease_spring_t first = ease_spring_angle(near, 3, tuning, tiny);
    ease_spring_t split = ease_spring_angle(first, 3, tuning, EASE_TEST_STEP_S);
    ease_spring_t whole = ease_spring_angle(near, 3, tuning, tiny + EASE_TEST_STEP_S);
    test_check(first.value >= near.value && split.velocity > 0 &&
               fabsf(split.value - whole.value) < EASE_TEST_SPRING_EPS &&
               fabsf(split.velocity - whole.velocity) < EASE_TEST_SPRING_EPS,
               "short arc survives a tiny first frame near the half-turn boundary");
    const float wrapped = -0.54904933f; /* FLT_MAX radians modulo a turn. */
    ease_spring_t end = ease_spring_angle(near, FLT_MAX, tuning, FLT_MAX);
    float instant = ease_damp_angle(0, FLT_MAX, 0, EASE_TEST_STEP_S);
    test_check(fabsf(instant - wrapped) < EASE_TEST_DAMP_EPS &&
               fabsf(end.value - wrapped) < EASE_TEST_DAMP_EPS, "wrap a large accumulated angle");
}
