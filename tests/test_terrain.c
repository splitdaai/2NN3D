/* test_terrain.c: heightfield sampling, limits, the grid mesh, and image load. */

#include <math.h>
#include <stdio.h>

#include "nn3d/path.h"
#include "nn3d/terrain.h"
#include "test.h"

enum {
    TERRAIN_TEST_GRID = 3,
    TERRAIN_TEST_CELLS = 2,
    TERRAIN_TEST_INDICES = 24,
    TERRAIN_TEST_PIXELS = 9,
    TERRAIN_TEST_CENTER = 4
};

static const float TERRAIN_TEST_CELL_M = 2.0f;
static const float TERRAIN_TEST_PEAK_M = 4.0f;
static const float TERRAIN_TEST_FLAT_M = 1.5f;
static const float TERRAIN_TEST_FAR_M = 100.0f;
static const unsigned char TERRAIN_TEST_WHITE = 255;

/* Flat fields report their height inside and outside the span. */
static void test_terrain_flat(void);

/* A single raised sample interpolates linearly toward its neighbours. */
static void test_terrain_bilinear(void);

/* Compare both triangle interiors and the shared diagonal with the emitted mesh. */
static void test_terrain_surface(void);

/* The grid mesh has the expected size and winds upward. */
static void test_terrain_mesh(void);

/* Bad sizes, pointers, and empty terrains are rejected. */
static void test_terrain_errors(void);

/* A 3x3 image with a white centre pixel loads as a peak at the origin. */
static void test_terrain_image(const char *dir);

/* Both constructors reject nonfinite spacing. The path names a valid height image. */
static void test_terrain_nonfinite_cells(const char *path);

/* Writes a binary PGM of TERRAIN_TEST_GRID squared pixels. */
static bool test_terrain_write_pgm(const char *path, const unsigned char *pixels);

void test_terrain_run(const char *dir)
{
    test_terrain_flat();
    test_terrain_bilinear();
    test_terrain_surface();
    test_terrain_mesh();
    test_terrain_errors();
    test_terrain_image(dir);
}

static void test_terrain_flat(void)
{
    terrain_t terrain;
    float height_m = 0.0f;
    vec3_t normal = vec_zero();

    if (!test_check(terrain_init_flat(&terrain, TERRAIN_TEST_GRID, TERRAIN_TEST_CELL_M,
                                      TERRAIN_TEST_FLAT_M) == TERRAIN_OK, "flat init"))
        return;
    test_check(terrain_height(&terrain, &height_m, 0.0f, 0.0f) == TERRAIN_OK, "flat height");
    test_check(test_near(height_m, TERRAIN_TEST_FLAT_M), "flat height value");
    terrain_height(&terrain, &height_m, TERRAIN_TEST_FAR_M, 0.0f);
    test_check(test_near(height_m, TERRAIN_TEST_FLAT_M), "flat height past the span");
    test_check(terrain_normal(&terrain, &normal, 0.0f, 0.0f) == TERRAIN_OK, "flat normal");
    test_check(test_near_vec(normal, vec_up()), "flat normal is up");
    terrain_deinit(&terrain);
    test_check(terrain.height_m == NULL, "deinit empties the terrain");
}

static void test_terrain_bilinear(void)
{
    terrain_t terrain;
    float height_m = 0.0f;
    float half_cell_m = TERRAIN_TEST_CELL_M / (float)TERRAIN_TEST_CELLS;

    if (!test_check(terrain_init_flat(&terrain, TERRAIN_TEST_GRID, TERRAIN_TEST_CELL_M, 0.0f)
                    == TERRAIN_OK, "bilinear init"))
        return;
    terrain.height_m[TERRAIN_TEST_CENTER] = TERRAIN_TEST_PEAK_M;
    terrain_height(&terrain, &height_m, 0.0f, 0.0f);
    test_check(test_near(height_m, TERRAIN_TEST_PEAK_M), "centre sample is at the origin");
    terrain_height(&terrain, &height_m, half_cell_m, 0.0f);
    test_check(test_near(height_m, TERRAIN_TEST_PEAK_M / (float)TERRAIN_TEST_CELLS),
               "halfway to a neighbour is half the peak");
    terrain_height(&terrain, &height_m, TERRAIN_TEST_CELL_M, TERRAIN_TEST_CELL_M);
    test_check(test_near(height_m, 0.0f), "corner sample");
    terrain_deinit(&terrain);
}

static void test_terrain_surface(void)
{
    float heights[] = { 0, 4, 8, 2 };
    terrain_t terrain = { .height_m = heights, .grid = 2, .cell_m = 2, .outside_m = -1 };
    mesh_cpu_t mesh = {0};
    float height_m = 0;

    if (!test_check(terrain_build_mesh(&terrain, &mesh) == TERRAIN_OK, "saddle mesh"))
        return;
    for (size_t i = 0; i < mesh.index_count; i += 3) {
        mesh_vertex_t a = mesh.vertices[mesh.indices[i]];
        mesh_vertex_t b = mesh.vertices[mesh.indices[i + 1]];
        mesh_vertex_t c = mesh.vertices[mesh.indices[i + 2]];
        float x = (a.px + b.px + c.px) / 3;
        float z = (a.pz + b.pz + c.pz) / 3;
        test_check(terrain_surface_height(&terrain, &height_m, x, z) == TERRAIN_OK &&
                   test_near(height_m, (a.py + b.py + c.py) / 3), "height at triangle centroid");
    }
    mesh_cpu_deinit(&mesh);
    test_check(terrain_surface_height(&terrain, &height_m, 0, 0) == TERRAIN_OK && height_m == 1,
               "shared diagonal uses two mesh vertices");
    test_check(terrain_height(&terrain, &height_m, 0, 0) == TERRAIN_OK && height_m == 3.5f,
               "bilinear query still blends four corners");
    test_check(terrain_surface_height(&terrain, &height_m, 1, 0) == TERRAIN_OK && height_m == 3 &&
               terrain_surface_height(&terrain, &height_m, 0, 1) == TERRAIN_OK && height_m == 5 &&
               terrain_surface_height(&terrain, &height_m, 1, 1) == TERRAIN_OK && height_m == 2,
               "positive edges and final corner");
    test_check(terrain_surface_height(&terrain, &height_m, 2, 0) == TERRAIN_OK && height_m == -1,
               "outside the mesh");
    test_check(terrain_surface_height(&terrain, &height_m, NAN, 0) == TERRAIN_ERR_ARG &&
               terrain_surface_height(&terrain, NULL, 0, 0) == TERRAIN_ERR_ARG &&
               terrain_height(&terrain, &height_m, 0, INFINITY) == TERRAIN_ERR_ARG &&
               height_m == -1,
               "invalid queries preserve output");
}

static void test_terrain_mesh(void)
{
    terrain_t terrain;
    mesh_cpu_t cpu = { .vertices = NULL, .indices = NULL };

    if (!test_check(terrain_init_flat(&terrain, TERRAIN_TEST_GRID, TERRAIN_TEST_CELL_M, 0.0f)
                    == TERRAIN_OK, "mesh init"))
        return;
    if (test_check(terrain_build_mesh(&terrain, &cpu) == TERRAIN_OK, "mesh build")) {
        test_check(cpu.vertex_count == (size_t)TERRAIN_TEST_PIXELS, "one vertex per sample");
        test_check(cpu.index_count == (size_t)TERRAIN_TEST_INDICES, "two triangles per cell");
        test_check(test_near(cpu.vertices[0].px, -TERRAIN_TEST_CELL_M), "first vertex at -half");
        test_check(test_near(cpu.vertices[TERRAIN_TEST_PIXELS - 1].u, 1.0f), "last vertex u is 1");
        test_check(test_near(cpu.vertices[0].ny, 1.0f), "flat mesh normal is up");
    }
    mesh_cpu_deinit(&cpu);
    terrain_deinit(&terrain);
}

static void test_terrain_errors(void)
{
    terrain_t terrain = { .height_m = NULL };
    mesh_cpu_t cpu = { .vertices = NULL, .indices = NULL };
    float height_m = 0.0f;

    test_check(terrain_init_flat(NULL, TERRAIN_TEST_GRID, 1.0f, 0.0f) == TERRAIN_ERR_ARG,
               "flat null");
    test_check(terrain_init_flat(&terrain, TERRAIN_TEST_GRID, 0.0f, 0.0f) == TERRAIN_ERR_ARG,
               "zero cell rejected");
    test_check(terrain_init_flat(&terrain, 1, 1.0f, 0.0f) == TERRAIN_ERR_LIMIT,
               "grid below minimum");
    test_check(terrain_init_flat(&terrain, (size_t)TERRAIN_MAX_GRID + 1, 1.0f, 0.0f)
               == TERRAIN_ERR_LIMIT, "grid above maximum");
    test_check(terrain_height(&terrain, &height_m, 0.0f, 0.0f) == TERRAIN_ERR_ARG,
               "empty terrain has no height");
    test_check(terrain_build_mesh(&terrain, &cpu) == TERRAIN_ERR_ARG, "empty terrain has no mesh");
    test_check(terrain_init_image(&terrain, "no-such-file.pgm", 1.0f, 1.0f) == TERRAIN_ERR_FILE,
               "missing image");
    terrain_deinit(&terrain);
}

static void test_terrain_image(const char *dir)
{
    char path[PATH_BYTES];
    terrain_t terrain = { .height_m = NULL };
    unsigned char pixels[TERRAIN_TEST_PIXELS] = { 0 };
    float height_m = 0.0f;

    pixels[TERRAIN_TEST_CENTER] = TERRAIN_TEST_WHITE;
    if (!test_check(test_path(path, dir, "nn3d_test_height.pgm"), "image path"))
        return;
    if (!test_check(test_terrain_write_pgm(path, pixels), "image fixture"))
        return;
    test_terrain_nonfinite_cells(path);
    if (test_check(terrain_init_image(&terrain, path, TERRAIN_TEST_CELL_M, TERRAIN_TEST_PEAK_M)
                   == TERRAIN_OK, "image load")) {
        test_check(terrain.grid == (size_t)TERRAIN_TEST_GRID, "grid follows the image");
        terrain_height(&terrain, &height_m, 0.0f, 0.0f);
        test_check(test_near(height_m, TERRAIN_TEST_PEAK_M), "white maps to the height scale");
        terrain_height(&terrain, &height_m, TERRAIN_TEST_FAR_M, 0.0f);
        test_check(test_near(height_m, 0.0f), "image terrain is zero past the span");
    }
    terrain_deinit(&terrain);
}

static void test_terrain_nonfinite_cells(const char *path)
{
    const float cells[] = { NAN, INFINITY };
    terrain_t terrain = {0};

    for (size_t i = 0; i < sizeof(cells) / sizeof(cells[0]); i++) {
        terrain_status_t flat = terrain_init_flat(&terrain, TERRAIN_TEST_GRID, cells[i], 0);
        test_check(flat == TERRAIN_ERR_ARG && terrain.height_m == NULL,
                   "flat terrain rejects nonfinite cell size");
        terrain_deinit(&terrain);
        terrain_status_t image = terrain_init_image(&terrain, path, cells[i], TERRAIN_TEST_PEAK_M);
        test_check(image == TERRAIN_ERR_ARG && terrain.height_m == NULL,
                   "image terrain rejects nonfinite cell size");
        terrain_deinit(&terrain);
    }
}

static bool test_terrain_write_pgm(const char *path, const unsigned char *pixels)
{
    FILE *file = fopen(path, "wb");

    if (file == NULL)
        return false;
    fprintf(file, "P5\n%d %d\n255\n", TERRAIN_TEST_GRID, TERRAIN_TEST_GRID);

    bool wrote = fwrite(pixels, 1, (size_t)TERRAIN_TEST_PIXELS, file)
              == (size_t)TERRAIN_TEST_PIXELS;
    bool closed = fclose(file) == 0;
    return wrote && closed;
}
