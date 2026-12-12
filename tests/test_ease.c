/* test_ease.c: timing, spring state and short-arc motion without a display. */

#include <float.h>
#include <math.h>

#include "nn3d/ease.h"
#include "test.h"

enum { EASE_SAMPLES = 1024 };

static const float DAMP_EPS = 1e-5f;
static const float SPRING_EPS = 1e-4f;
static const float STEP_S = 0.0166666666666667f; /* 60 Hz */
static const float FREQ_HZ = 2.0f;
static const float HALF_LIFE_S = 0.1f;
static const float UNDERDAMPED = 0.5f;

/* Sample every curve, including both sides of the input interval. */
static void test_ease_curves(void);

/* Check the half-life and composition of scalar and vector damping. */
static void test_ease_damping(void);

/* Compare a whole step to two half steps with nonzero initial velocity. */
static void test_ease_steps(float ratio);

/* Check frequency units, critical damping and overshoot from rest. */
static void test_ease_response(void);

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
    test_ease_angles();
}

static void test_ease_curves(void)
{
    const float quarter[EASE_COUNT] = {
        0.25f, 0.0625f, 0.4375f, 0.125f, 0.015625f, 0.578125f, 0.0625f,
        0.15625f, 0.8174097f, 0.9116117f, 0.47265625f
    };
    for (int k = 0; k < EASE_COUNT; k++) {
        ease_kind_t kind = (ease_kind_t)k;
        test_check(ease_eval(kind, -1) == 0 && ease_eval(kind, 0) == 0, "curve start");
        test_check(ease_eval(kind, 1) == 1 && ease_eval(kind, 2) == 1, "curve end");
        test_check(fabsf(ease_eval(kind, 0.25f) - quarter[k]) < DAMP_EPS, "curve at quarter");
        bool overshot = false;
        bool decreased = false;
        float previous = 0;
        for (int i = 1; i <= EASE_SAMPLES; i++) {
            float sample = ease_eval(kind, (float)i / (float)EASE_SAMPLES);
            test_check(isfinite(sample), "finite curve");
            decreased |= sample < previous;
            overshot |= sample > 1;
            previous = sample;
        }
        test_check(decreased == (kind == EASE_BACK_OUT || kind == EASE_ELASTIC_OUT ||
                                 kind == EASE_BOUNCE_OUT), "curve monotonicity");
        test_check(overshot == (kind == EASE_BACK_OUT || kind == EASE_ELASTIC_OUT),
                   "curve overshoot");
    }
}

static void test_ease_damping(void)
{
    float half = ease_damp(-2, 8, HALF_LIFE_S, STEP_S);
    float split = ease_damp(half, 8, HALF_LIFE_S, STEP_S);
    float full = ease_damp(-2, 8, HALF_LIFE_S, STEP_S + STEP_S);
    test_check(fabsf(full - split) < DAMP_EPS, "damping split step");
    test_check(ease_damp(-2, 8, HALF_LIFE_S, HALF_LIFE_S) == 3, "half the distance");
    test_check(ease_damp(-2, 8, 0, STEP_S) == 8, "instant damping");
    test_check(ease_damp(-2, 8, 0, 0) == -2, "zero time leaves value alone");
    test_check(ease_damp(-FLT_MAX, 8, HALF_LIFE_S, FLT_MAX) == 8, "long damper step");

    vec3_t start = vec_make(-2, 3, 1);
    vec3_t target = vec_make(8, -1, 1);
    vec3_t middle = ease_damp_vec(start, target, HALF_LIFE_S, STEP_S);
    vec3_t end = ease_damp_vec(middle, target, HALF_LIFE_S, STEP_S);
    vec3_t once = ease_damp_vec(start, target, HALF_LIFE_S, STEP_S + STEP_S);
    test_check(vec_near(end, once, DAMP_EPS) && fabsf(end.x - full) < DAMP_EPS,
               "vector damping split step");
}

static void test_ease_steps(float ratio)
{
    ease_spring_t start = { .value = -2, .velocity = 3 };
    ease_spring_t half = ease_spring(start, 1, FREQ_HZ, ratio, STEP_S);
    ease_spring_t split = ease_spring(half, 1, FREQ_HZ, ratio, STEP_S);
    ease_spring_t full = ease_spring(start, 1, FREQ_HZ, ratio, STEP_S + STEP_S);
    test_check(fabsf(split.value - full.value) < SPRING_EPS, "spring split position");
    test_check(fabsf(split.velocity - full.velocity) < SPRING_EPS, "spring split velocity");

    ease_spring_vec_t initial = { .value = {-2, 2, 1}, .velocity = {3, -3, 0} };
    vec3_t goal = vec_make(1, -1, 1);
    ease_spring_vec_t mid = ease_spring_vec(initial, goal, FREQ_HZ, ratio, STEP_S);
    ease_spring_vec_t end = ease_spring_vec(mid, goal, FREQ_HZ, ratio, STEP_S);
    test_check(vec_near(end.value, vec_make(full.value, -full.value, 1), SPRING_EPS),
               "vector spring split position");
    test_check(vec_near(end.velocity, vec_make(full.velocity, -full.velocity, 0), SPRING_EPS),
               "vector spring split velocity");
    if (ratio > 0) {
        ease_spring_t settled = ease_spring(start, 1, FREQ_HZ, ratio, FLT_MAX);
        test_check(settled.value == 1 && settled.velocity == 0, "long spring step");
    }
}

static void test_ease_response(void)
{
    ease_spring_t critical = {0};
    ease_spring_t bouncy = {0};
    bool overshot = false;
    for (int i = 0; i < EASE_SAMPLES; i++) {
        critical = ease_spring(critical, 1, FREQ_HZ, 1, STEP_S);
        bouncy = ease_spring(bouncy, 1, FREQ_HZ, UNDERDAMPED, STEP_S);
        test_check(critical.value <= 1, "critical spring stays below target");
        overshot |= bouncy.value > 1;
    }
    test_check(fabsf(critical.value - 1) < SPRING_EPS, "critical spring settles");
    test_check(overshot, "underdamped spring overshoots");

    ease_spring_t start = { .value = 1 };
    ease_spring_t opposite = ease_spring(start, 0, FREQ_HZ, 0, 0.5f / FREQ_HZ);
    test_check(fabsf(opposite.value + 1) < SPRING_EPS &&
               fabsf(opposite.velocity) < SPRING_EPS, "free spring half period");
    ease_spring_t paused = ease_spring(opposite, 1, FREQ_HZ, 1, 0);
    test_check(paused.value == opposite.value && paused.velocity == opposite.velocity,
               "zero time preserves spring state");
}

static void test_ease_angles(void)
{
    const float radians = 0.01745329252f;
    float a = 350 * radians;
    float b = 10 * radians;
    test_check(fabsf(ease_damp_angle(a, b, HALF_LIFE_S, HALF_LIFE_S)) < DAMP_EPS,
               "angle damps through zero");
    test_check(fabsf(ease_damp_angle(b, a, HALF_LIFE_S, HALF_LIFE_S)) < DAMP_EPS,
               "angle damps back through zero");
    ease_spring_t forward = { .value = a };
    ease_spring_t reverse = { .value = b };
    forward = ease_spring_angle(forward, b, FREQ_HZ, 1, STEP_S);
    reverse = ease_spring_angle(reverse, a, FREQ_HZ, 1, STEP_S);
    test_check(forward.velocity > 0 && forward.value > -b && forward.value < 0,
               "angle spring approaches zero from below");
    test_check(reverse.velocity < 0 && reverse.value < b && reverse.value > 0,
               "angle spring approaches zero from above");
    forward = ease_spring_angle(forward, b, FREQ_HZ, 1, FLT_MAX);
    test_check(forward.value == b && forward.velocity == 0, "angle spring settles");
}
