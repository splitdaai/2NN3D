/* test_windsock.c: cloth on a moving mount at the fixed step, without a window. */

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "nn3d/windsock.h"
#include "test.h"

enum { WINDSOCK_TEST_BANDS = 3, WINDSOCK_TEST_TAIL = WINDSOCK_TEST_BANDS - 1 };
enum { WINDSOCK_TEST_HZ = 60, WINDSOCK_TEST_SETTLE = 2 * WINDSOCK_TEST_HZ };
static const float WINDSOCK_TEST_STEP_S = 1.0f / (float)WINDSOCK_TEST_HZ;
static const float WINDSOCK_TEST_EPS = 1e-4f;
static const vec3_t WINDSOCK_TEST_HEADWIND = {.z = 8};
static const windsock_cfg_t WINDSOCK_TEST_CFG = {
    .bands = WINDSOCK_TEST_BANDS, .width_m = {0.22f, 0.17f, 0.12f},
    .length_m = 0.18f, .stretch_m = 0.09f, .flat = 0.45f,
    .full_mps = 6, .turn_min_mps = 0.15f,
    .hang_rad = 1.18f, .lift_rad = 1.04f, .climb_rad_per_mps = 0.08f,
    .filter_s = 0.045f, .turn_s = 0.06f, .fill_s = 0.12f,
    .trail = {.frequency_hz = 2.6f, .damping_ratio = 0.82f},
    .lift = {.frequency_hz = 3.2f, .damping_ratio = 0.74f},
    .stretch = {.frequency_hz = 2.4f, .damping_ratio = 0.65f},
    .gust_mps = {.x = -5}, .gust_s = 2.4f
};

/* A windsock at rest with the shared test shape. */
static windsock_t test_windsock_make(void);

/* Hold one local airflow for a number of fixed steps, checking the joints throughout. */
static void test_windsock_hold(windsock_t *windsock, vec3_t airflow, size_t steps);

/* The center of the last band with the mount at the origin. */
static vec3_t test_windsock_tail(const windsock_t *windsock);

/* Each band starts where the preceding one ends, the first at tip. */
static bool test_windsock_is_joined(const windsock_t *windsock, vec3_t tip);

/* Compare every field that a step can change. NaN never matches. */
static bool test_windsock_is_same(const windsock_t *a, const windsock_t *b);

/* One changed setting must fail and leave the windsock alone. */
static void test_windsock_refuses(windsock_cfg_t cfg, const char *name);

/* Check NULL arguments, invalid shapes and use before init. */
static void test_windsock_args(void);

/* Check invalid speeds, angles, times and springs. */
static void test_windsock_response_args(void);

/* Check calm air, lift from driving and the return to rest after braking. */
static void test_windsock_lift(void);

/* A turn moves down the cloth and ends downwind of a crosswind. */
static void test_windsock_turn(void);

/* Zero and negative time hold the pose. Nonfinite input is refused. */
static void test_windsock_time(void);

/* World motion and wind arrive on the mount's axes wherever the ground tilts it. */
static void test_windsock_flow(void);

/* Check one gust at a quarter of its rise, at its peak and at its end. */
static void test_windsock_curve(const windsock_t *fresh, ease_kind_t kind);

/* Each gust uses the next curve, and reset starts over from the first. */
static void test_windsock_gusts(void);

/* One band and the most bands both stay joined. */
static void test_windsock_sizes(void);

void test_windsock_run(void)
{
    test_windsock_args();
    test_windsock_response_args();
    test_windsock_lift();
    test_windsock_turn();
    test_windsock_time();
    test_windsock_flow();
    test_windsock_gusts();
    test_windsock_sizes();
}

static windsock_t test_windsock_make(void)
{
    windsock_t windsock = {0};
    test_check(windsock_init(&windsock, &WINDSOCK_TEST_CFG) == WINDSOCK_OK, "windsock starts");
    return windsock;
}

static void test_windsock_hold(windsock_t *windsock, vec3_t airflow, size_t steps)
{
    static const vec3_t tip = {.x = 0.3f, .y = 2, .z = -0.7f};
    bool stepped = true;
    bool joined = true;
    for (size_t i = 0; i < steps; i++) {
        stepped = windsock_step(windsock, airflow, WINDSOCK_TEST_STEP_S) == WINDSOCK_OK && stepped;
        joined = test_windsock_is_joined(windsock, tip) && joined;
    }
    test_check(stepped, "windsock steps in steady air");
    test_check(joined, "windsock bands stay joined");
}

static vec3_t test_windsock_tail(const windsock_t *windsock)
{
    return windsock_pose(windsock, vec_zero()).bands[windsock->cfg.bands - 1].position;
}

static bool test_windsock_is_joined(const windsock_t *windsock, vec3_t tip)
{
    windsock_pose_t pose = windsock_pose(windsock, tip);
    vec3_t joint = tip;
    for (size_t i = 0; i < windsock->cfg.bands; i++) {
        windsock_transform_t band = pose.bands[i];
        vec3_t half = vec_scale(mat_forward(quat_matrix(band.rotation)), band.scale.z * 0.5f);
        if (!(vec_length(vec_sub(vec_add(band.position, half), joint)) <= WINDSOCK_TEST_EPS))
            return false;
        joint = vec_sub(band.position, half);
    }
    return true;
}

static bool test_windsock_is_same(const windsock_t *a, const windsock_t *b)
{
    for (size_t i = 0; i < WINDSOCK_MAX_BANDS; i++) {
        if (a->bands[i].yaw_rad != b->bands[i].yaw_rad ||
            a->bands[i].lift_rad.value != b->bands[i].lift_rad.value ||
            a->bands[i].lift_rad.velocity != b->bands[i].lift_rad.velocity)
            return false;
    }
    return vec_near(a->wind_mps, b->wind_mps, 0) &&
           vec_near(a->tail_mps.value, b->tail_mps.value, 0) &&
           vec_near(a->tail_mps.velocity, b->tail_mps.velocity, 0) &&
           a->fullness == b->fullness && a->extension.value == b->extension.value &&
           a->extension.velocity == b->extension.velocity && a->gust == b->gust &&
           a->remaining_s == b->remaining_s;
}

static void test_windsock_refuses(windsock_cfg_t cfg, const char *name)
{
    windsock_t windsock = test_windsock_make();
    test_windsock_hold(&windsock, WINDSOCK_TEST_HEADWIND, 1);
    windsock_t before = windsock;
    test_check(windsock_init(&windsock, &cfg) == WINDSOCK_ERR_ARG, name);
    test_check(test_windsock_is_same(&windsock, &before) &&
               windsock.cfg.bands == before.cfg.bands, "refused settings change nothing");
}

static void test_windsock_args(void)
{
    windsock_t windsock = {0};
    test_check(windsock_init(NULL, &WINDSOCK_TEST_CFG) == WINDSOCK_ERR_ARG, "windsock needs state");
    test_check(windsock_init(&windsock, NULL) == WINDSOCK_ERR_ARG, "windsock needs settings");
    test_check(windsock_step(NULL, vec_zero(), 1) == WINDSOCK_ERR_ARG, "step needs a windsock");
    test_check(windsock_step(&windsock, vec_zero(), 1) == WINDSOCK_ERR_ARG, "step needs init");
    test_check(windsock_label(NULL) == NULL, "no windsock has no label");
    test_check(vec_near(windsock_pose(NULL, vec_make(1, 1, 1)).bands[0].scale, vec_zero(), 0),
               "no windsock has no pose");
    windsock_gust(NULL);
    windsock_reset(NULL);

    windsock_cfg_t cfg = WINDSOCK_TEST_CFG;
    cfg.bands = 0;
    test_windsock_refuses(cfg, "windsock needs a band");
    cfg.bands = WINDSOCK_MAX_BANDS + 1;
    test_windsock_refuses(cfg, "windsock limits its bands");
    cfg.bands = WINDSOCK_TEST_BANDS + 1;
    test_windsock_refuses(cfg, "every band needs a width");
    cfg = WINDSOCK_TEST_CFG;
    cfg.length_m = NAN;
    test_windsock_refuses(cfg, "band length is finite");
    cfg = WINDSOCK_TEST_CFG;
    cfg.flat = 1.5f;
    test_windsock_refuses(cfg, "empty cloth is no thicker than full cloth");
}

static void test_windsock_response_args(void)
{
    windsock_cfg_t cfg = WINDSOCK_TEST_CFG;
    cfg.full_mps = 0;
    test_windsock_refuses(cfg, "full airflow is positive");
    cfg = WINDSOCK_TEST_CFG;
    cfg.lift_rad = cfg.hang_rad + 1;
    test_windsock_refuses(cfg, "cloth rises no higher than level");
    cfg = WINDSOCK_TEST_CFG;
    cfg.fill_s = -1;
    test_windsock_refuses(cfg, "half-lives are not negative");
    cfg = WINDSOCK_TEST_CFG;
    cfg.gust_s = 0;
    test_windsock_refuses(cfg, "a gust takes time");
    cfg = WINDSOCK_TEST_CFG;
    cfg.gust_mps.y = INFINITY;
    test_windsock_refuses(cfg, "a gust is finite");
    cfg = WINDSOCK_TEST_CFG;
    cfg.trail.frequency_hz = 0;
    test_windsock_refuses(cfg, "springs need a frequency");
}

static void test_windsock_lift(void)
{
    windsock_t windsock = test_windsock_make();
    vec3_t rest = test_windsock_tail(&windsock);
    float empty_m = windsock_pose(&windsock, vec_zero()).bands[0].scale.y;
    test_windsock_hold(&windsock, vec_zero(), WINDSOCK_TEST_SETTLE);
    test_check(vec_near(test_windsock_tail(&windsock), rest, WINDSOCK_TEST_EPS),
               "windsock hangs in calm air");
    test_windsock_hold(&windsock, WINDSOCK_TEST_HEADWIND, WINDSOCK_TEST_SETTLE);
    vec3_t raised = test_windsock_tail(&windsock);
    test_check(raised.z > 0.6f && raised.y > -0.2f, "windsock lifts behind a moving mount");
    test_check(windsock_pose(&windsock, vec_zero()).bands[0].scale.y > empty_m,
               "windsock fills with air");
    test_windsock_hold(&windsock, vec_zero(), WINDSOCK_TEST_SETTLE);
    test_check(vec_near(test_windsock_tail(&windsock), rest, WINDSOCK_TEST_EPS),
               "windsock settles after braking");
}

static void test_windsock_turn(void)
{
    static const vec3_t crosswind = {.x = -8};
    windsock_t windsock = test_windsock_make();
    test_windsock_hold(&windsock, WINDSOCK_TEST_HEADWIND, WINDSOCK_TEST_SETTLE);
    test_windsock_hold(&windsock, crosswind, 1);
    test_check(windsock.bands[0].yaw_rad < windsock.bands[WINDSOCK_TEST_TAIL].yaw_rad,
               "the mouth turns before the tail");
    test_windsock_hold(&windsock, crosswind, WINDSOCK_TEST_HZ);
    test_check(test_windsock_tail(&windsock).x < -0.6f, "windsock trails a crosswind");
    test_windsock_hold(&windsock, vec_make(5, 0, -5), WINDSOCK_TEST_SETTLE);
    vec3_t ahead = test_windsock_tail(&windsock);
    test_check(ahead.x > 0.4f && ahead.z < -0.4f, "a tailwind carries the cloth ahead");
}

static void test_windsock_time(void)
{
    windsock_t windsock = test_windsock_make();
    test_windsock_hold(&windsock, WINDSOCK_TEST_HEADWIND, WINDSOCK_TEST_HZ / 4);
    windsock_gust(&windsock);
    windsock_t before = windsock;
    test_check(windsock_step(&windsock, vec_zero(), 0) == WINDSOCK_OK &&
               windsock_step(&windsock, vec_zero(), -1) == WINDSOCK_OK &&
               test_windsock_is_same(&windsock, &before), "no time holds the pose");
    test_check(windsock_step(&windsock, vec_make(NAN, 0, 0), 1) == WINDSOCK_ERR_ARG &&
               windsock_step(&windsock, vec_make(0, INFINITY, 0), 1) == WINDSOCK_ERR_ARG &&
               windsock_step(&windsock, vec_zero(), NAN) == WINDSOCK_ERR_ARG &&
               test_windsock_is_same(&windsock, &before), "nonfinite input changes nothing");
}

static void test_windsock_flow(void)
{
    /* Pitch, yaw and roll on flat ground, up a ramp and along the side of a hill. */
    static const vec3_t ground[] = {{0}, {.x = 0.3f, .y = 0.8f}, {-0.1f, -2.1f, 0.25f}};
    static const vec3_t gale = {.x = 7, .y = 1, .z = -3};
    static const vec3_t expected = {.x = -0.5f, .y = 0.2f, .z = 6};
    for (size_t i = 0; i < sizeof(ground) / sizeof(ground[0]); i++) {
        mat4_t mount = quat_matrix(quat_from_euler(ground[i]));
        /* Drive at 6 m/s while sliding a little to the right and settling on the springs. */
        vec3_t drive = vec_scale(mat_forward(mount), 6);
        vec3_t slide = vec_add(vec_scale(mat_right(mount), 0.5f),
                               vec_scale(mat_up_axis(mount), -0.2f));
        vec3_t velocity = vec_add(drive, slide);
        test_check(vec_near(windsock_airflow(mount, velocity, vec_zero()), expected,
                            WINDSOCK_TEST_EPS), "driving blows against each axis of the mount");
        test_check(vec_near(windsock_airflow(mount, vec_zero(), vec_scale(velocity, -1)), expected,
                            WINDSOCK_TEST_EPS), "wind over a parked mount feels like driving");
        test_check(vec_near(windsock_airflow(mount, vec_add(velocity, gale), gale), expected,
                            WINDSOCK_TEST_EPS), "only motion through the air counts");
        /* Backing up at 5 m/s puts the wind behind the mount, level or leaning. */
        test_check(vec_near(windsock_airflow(mount, vec_scale(mat_forward(mount), -5), vec_zero()),
                            vec_make(0, 0, -5), WINDSOCK_TEST_EPS), "backing up blows from behind");
    }
}

static void test_windsock_curve(const windsock_t *fresh, ease_kind_t kind)
{
    float whole_s = WINDSOCK_TEST_CFG.gust_s;
    const char *label = windsock_label(fresh);
    test_check(label && label[0], "a gust names its curve");
    windsock_t rising = *fresh;
    windsock_t peak = *fresh;
    windsock_t end = *fresh;
    /* Steady air for the same time gives the share that the airflow filter lets through. */
    windsock_t steady = test_windsock_make();
    test_check(windsock_step(&steady, vec_make(-1, 0, 0), whole_s / 8) == WINDSOCK_OK &&
               windsock_step(&rising, vec_zero(), whole_s / 8) == WINDSOCK_OK &&
               windsock_step(&peak, vec_zero(), whole_s / 2) == WINDSOCK_OK &&
               windsock_step(&end, vec_zero(), whole_s) == WINDSOCK_OK, "a gust advances");
    float expected = steady.wind_mps.x * 5 * ease_eval(kind, 0.25f);
    test_check(fabsf(rising.wind_mps.x - expected) < WINDSOCK_TEST_EPS,
               "a gust follows its curve");
    test_check(peak.wind_mps.x < -4, "a gust peaks halfway");
    test_check(windsock_label(&end) == NULL && fabsf(end.wind_mps.x) < WINDSOCK_TEST_EPS,
               "a gust ends calm");
}

static void test_windsock_gusts(void)
{
    windsock_t windsock = test_windsock_make();
    test_check(windsock_label(&windsock) == NULL, "no gust has no label");
    for (size_t i = 0; i < EASE_COUNT; i++) {
        windsock_gust(&windsock);
        test_windsock_curve(&windsock, (ease_kind_t)i);
    }
    windsock_gust(&windsock);
    const char *label = windsock_label(&windsock);
    test_check(label && strcmp(label, "LINEAR") == 0, "gusts wrap to the first curve");

    windsock_gust(&windsock);
    test_windsock_hold(&windsock, WINDSOCK_TEST_HEADWIND, WINDSOCK_TEST_HZ);
    windsock_reset(&windsock);
    windsock_t fresh = test_windsock_make();
    test_check(test_windsock_is_same(&windsock, &fresh) &&
               windsock.cfg.bands == WINDSOCK_TEST_BANDS, "reset hangs at rest");
    windsock_gust(&windsock);
    label = windsock_label(&windsock);
    test_check(label && strcmp(label, "LINEAR") == 0, "reset starts over from the first curve");
}

static void test_windsock_sizes(void)
{
    static const size_t counts[] = {1, WINDSOCK_MAX_BANDS};
    for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
        windsock_cfg_t cfg = WINDSOCK_TEST_CFG;
        cfg.bands = counts[i];
        for (size_t band = 0; band < cfg.bands; band++)
            cfg.width_m[band] = 0.1f;
        windsock_t windsock = {0};
        test_check(windsock_init(&windsock, &cfg) == WINDSOCK_OK, "windsock accepts its limits");
        test_windsock_hold(&windsock, vec_make(5, 1, 5), WINDSOCK_TEST_HZ);
        test_check(test_windsock_tail(&windsock).x > 0, "any size trails downwind");
    }
}
