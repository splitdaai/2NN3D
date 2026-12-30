/* Compare every lane of projected world transforms against scalar WebAssembly. */

#include <assert.h>
#include <emscripten/emscripten.h>
#include <float.h>
#include <stdio.h>
#include <string.h>

#include "nn3d/mat.h"

enum {
    MATRIX_JOINTS = 128,
    MATRIX_CHILDREN = 2,
    MATRIX_FRAMES = 4096,
    MATRIX_TRIALS = 8,
    MATRIX_PRODUCTS = MATRIX_FRAMES * (MATRIX_JOINTS - 1) * 2
};

/* Compare every float bit, including signed zero, with the ordered scalar dot products. */
static bool matrix_matches(mat4_t left, mat4_t right);

/* Detect reassociation, lost subnormals or skipping the initial +0. */
static bool matrix_edges(void);

/* Check every combination in the borrowed pose palette against the scalar calculation. */
static bool matrix_palette(const mat4_t *poses);

/* Measure one timed trial with a borrowed palette of local transforms. */
static void matrix_trial(const mat4_t *poses, mat4_t projection, size_t trial);

/* Time a fixed hierarchy under a changing root. The borrowed poses outlive all trials. */
static void matrix_measure(const mat4_t *poses, mat4_t projection);

/* Deviation: the C runtime provides the entry signature. */
int main(int argc, char **argv)
{
    mat4_t poses[MATRIX_JOINTS] = {0};
    for (size_t i = 0; i < MATRIX_JOINTS; i++) {
        float x = (float)i;
        vec3_t angles = vec_make(x / 100, x / 200, x / 500);
        poses[i] = mat_from_trs(vec_make(x, x * 0.5f, -x), angles, vec_make(1, 1, 1));
    }
    if (!matrix_edges() || !matrix_palette(poses)) {
        fprintf(stderr, "Matrix product differs from scalar WebAssembly\n");
        return 1;
    }
    if (argc == 2 && strcmp(argv[1], "--time") == 0) {
        mat4_t projection = {0};
        mat_perspective_t lens = {
            .fov_y_rad = 1.12f, .aspect = 1.7f, .near_m = 0.1f, .far_m = 5000
        };
        if (mat_perspective(&projection, lens) != MAT_OK)
            return 1;
        matrix_measure(poses, projection);
    }
    return 0;
}

static bool matrix_matches(mat4_t left, mat4_t right)
{
    mat4_t product = mat_mul(left, right);
    for (size_t index = 0; index < MAT_FLOATS; index++) {
        size_t row = index % MAT_ORDER;
        size_t column = index - row;
        float expected = 0;
        for (size_t k = 0; k < MAT_ORDER; k++)
            expected += left.m[k * MAT_ORDER + row] * right.m[column + k];
        if (memcmp(&product.m[index], &expected, sizeof(expected)) != 0)
            return false;
    }
    return true;
}

static bool matrix_edges(void)
{
    const mat4_t rows = {.m = {
        0x1p25f, -0.0f, FLT_MIN, -2,
        1, -0.0f, 0, 3,
        -0x1p25f, -0.0f, 0, -5,
        1, -0.0f, 0, 7
    }};
    const mat4_t columns = {.m = {
        1, 1, 1, 1,
        0.5f, 2, 3, 4,
        -1, 0, 1, 2,
        1, -2, 3, -4
    }};
    return matrix_matches(rows, columns) && matrix_matches(columns, rows);
}

static bool matrix_palette(const mat4_t *poses)
{
    assert(poses != NULL);
    for (size_t i = 0; i < MATRIX_JOINTS * MATRIX_JOINTS; i++) {
        if (!matrix_matches(poses[i / MATRIX_JOINTS], poses[i % MATRIX_JOINTS]))
            return false;
    }
    return true;
}

static void matrix_measure(const mat4_t *poses, mat4_t projection)
{
    assert(poses != NULL);
    for (size_t trial = 0; trial < MATRIX_TRIALS; trial++)
        matrix_trial(poses, projection, trial);
}

static void matrix_trial(const mat4_t *poses, mat4_t projection, size_t trial)
{
    assert(poses != NULL);
    assert(trial < MATRIX_TRIALS);
    mat4_t world[MATRIX_JOINTS] = {0};
    mat4_t clip[MATRIX_JOINTS] = {0};
    float checksum = 0;
    double start = emscripten_get_now();
    for (size_t frame = 0; frame < MATRIX_FRAMES; frame++) {
        world[0] = poses[(frame + trial) % MATRIX_JOINTS];
        for (size_t i = 1; i < MATRIX_JOINTS; i++) {
            world[i] = mat_mul(world[(i - 1) / MATRIX_CHILDREN], poses[i]);
            clip[i] = mat_mul(projection, world[i]);
        }
        checksum += clip[1 + frame % (MATRIX_JOINTS - 1)].m[(frame + trial) % MAT_FLOATS];
    }
    printf("%d products %.4f ms %a\n", MATRIX_PRODUCTS, emscripten_get_now() - start, checksum);
}
