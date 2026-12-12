/* terrain.c: owns the heightfield samples and the grid mesh built from them. */

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "stb_image.h"
#include "nn3d/terrain.h"

enum {
    TERRAIN_CELL_INDICES = 6,
    TERRAIN_IMAGE_CHANNELS = 1
};

static const float TERRAIN_NORMAL_EPS = 0.001f;
static const float TERRAIN_BYTE_MAX = 255.0f;
static const float TERRAIN_HALF = 0.5f;

/* A decoded height image. pixels is owned and freed with stbi_image_free. */
typedef struct {
    unsigned char *pixels;
    size_t side;
} terrain_image_t;

/* Corner heights in metres with fractional X and Z coordinates within the cell. */
typedef struct {
    float h00;
    float h10;
    float h01;
    float h11;
    float tx;
    float tz;
} terrain_cell_t;

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define TERRAIN_TRY(expr)                         \
    do {                                          \
        terrain_status_t terrain_try_s_ = (expr); \
        if (terrain_try_s_ != TERRAIN_OK)         \
            return terrain_try_s_;                \
    } while (0)

/* Allocates zeroed samples for a grid and stores its shape.
 * Fails with TERRAIN_ERR_LIMIT on a bad grid, TERRAIN_ERR_ALLOC on malloc. */
static terrain_status_t terrain_alloc(terrain_t *terrain, size_t grid, float cell_m);

/* Decodes a square one-channel image. The caller frees image->pixels.
 * Fails with TERRAIN_ERR_FILE or TERRAIN_ERR_LIMIT. */
static terrain_status_t terrain_decode(terrain_image_t *out_image, const char *path);

/* True when the terrain holds samples. */
static bool terrain_is_ready(const terrain_t *terrain);

/* Cells along one side. */
static size_t terrain_cells(const terrain_t *terrain);

/* Half-extent of the heightfield, in meters. */
static float terrain_half_m(const terrain_t *terrain);

/* True when the point lies inside the heightfield span. */
static bool terrain_contains(const terrain_t *terrain, float x_m, float z_m);

/* True when a public height query has valid storage and finite coordinates. */
static bool terrain_is_query_valid(const terrain_t *terrain, const float *out_height_m,
                                   float x_m, float z_m);

/* Locates an in-bounds point, repeating the last sample at each positive edge. */
static terrain_cell_t terrain_find_cell(const terrain_t *terrain, float x_m, float z_m);

/* Blends the four corners of the cell. */
static float terrain_bilinear_height(terrain_cell_t cell);

/* Interpolates the triangle emitted by terrain_write_cell at this point. */
static float terrain_triangle_height(terrain_cell_t cell);

/* Grid coordinate for a world axis, clamped to the grid. 0 is the -half edge. */
static float terrain_grid_coord(const terrain_t *terrain, float meters);

/* One stored sample. ix and iz are inside the grid. */
static float terrain_sample(const terrain_t *terrain, size_t ix, size_t iz);

/* Writes every grid vertex. vertices holds grid * grid entries. */
static void terrain_write_vertices(const terrain_t *terrain, mesh_vertex_t *vertices);

/* Position, normal, and texture coordinate of one grid vertex. */
static mesh_vertex_t terrain_make_vertex(const terrain_t *terrain, size_t ix, size_t iz);

/* Writes two triangles per cell. indices holds cells * cells * 6 entries. */
static void terrain_write_indices(const terrain_t *terrain, uint32_t *indices);

/* Writes two triangles for the cell whose low corner is vertex i00.
 * Winding is counter-clockwise from above. */
static void terrain_write_cell(uint32_t *indices, uint32_t i00, uint32_t row);

/* Y of the first triangle normal. Used to pin winding. */
static float terrain_first_normal_y(const mesh_cpu_t *cpu);

terrain_status_t terrain_init_flat(terrain_t *terrain, size_t grid, float cell_m,
                                   float height_m)
{
    if (terrain == NULL || !isfinite(cell_m) || cell_m <= 0.0f)
        return TERRAIN_ERR_ARG;
    TERRAIN_TRY(terrain_alloc(terrain, grid, cell_m));

    for (size_t idx = 0; idx < grid * grid; idx++)
        terrain->height_m[idx] = height_m;
    terrain->outside_m = height_m;
    return TERRAIN_OK;
}

terrain_status_t terrain_init_image(terrain_t *terrain, const char *path, float cell_m,
                                    float height_scale_m)
{
    terrain_image_t image = { .pixels = NULL, .side = 0 };

    if (terrain == NULL || path == NULL)
        return TERRAIN_ERR_ARG;
    if (!isfinite(cell_m) || cell_m <= 0.0f || height_scale_m <= 0.0f)
        return TERRAIN_ERR_ARG;
    *terrain = (terrain_t){ .height_m = NULL };
    TERRAIN_TRY(terrain_decode(&image, path));

    terrain_status_t status = terrain_alloc(terrain, image.side, cell_m);
    if (status != TERRAIN_OK) {
        stbi_image_free(image.pixels);
        return status;
    }
    for (size_t idx = 0; idx < image.side * image.side; idx++)
        terrain->height_m[idx] = ((float)image.pixels[idx] / TERRAIN_BYTE_MAX) * height_scale_m;
    stbi_image_free(image.pixels);
    return TERRAIN_OK;
}

void terrain_deinit(terrain_t *terrain)
{
    if (terrain == NULL)
        return;
    free(terrain->height_m);
    *terrain = (terrain_t){ .height_m = NULL };
}

terrain_status_t terrain_height(const terrain_t *terrain, float *out_height_m, float x_m,
                                float z_m)
{
    if (!terrain_is_query_valid(terrain, out_height_m, x_m, z_m))
        return TERRAIN_ERR_ARG;
    *out_height_m = terrain_contains(terrain, x_m, z_m)
                  ? terrain_bilinear_height(terrain_find_cell(terrain, x_m, z_m))
                  : terrain->outside_m;
    return TERRAIN_OK;
}

terrain_status_t terrain_surface_height(const terrain_t *terrain, float *out_height_m,
                                        float x_m, float z_m)
{
    if (!terrain_is_query_valid(terrain, out_height_m, x_m, z_m))
        return TERRAIN_ERR_ARG;
    *out_height_m = terrain_contains(terrain, x_m, z_m)
                  ? terrain_triangle_height(terrain_find_cell(terrain, x_m, z_m))
                  : terrain->outside_m;
    return TERRAIN_OK;
}

terrain_status_t terrain_normal(const terrain_t *terrain, vec3_t *out_normal, float x_m,
                                float z_m)
{
    float left = 0.0f;
    float right = 0.0f;
    float down = 0.0f;
    float up = 0.0f;

    if (out_normal == NULL || !terrain_is_ready(terrain))
        return TERRAIN_ERR_ARG;

    float step = terrain->cell_m;
    TERRAIN_TRY(terrain_height(terrain, &left, x_m - step, z_m));
    TERRAIN_TRY(terrain_height(terrain, &right, x_m + step, z_m));
    TERRAIN_TRY(terrain_height(terrain, &down, x_m, z_m - step));
    TERRAIN_TRY(terrain_height(terrain, &up, x_m, z_m + step));
    *out_normal = vec_normalize(vec_make(left - right, step + step, down - up));
    assert(out_normal->y > 0.0f);
    return TERRAIN_OK;
}

terrain_status_t terrain_build_mesh(const terrain_t *terrain, mesh_cpu_t *out_cpu)
{
    if (out_cpu == NULL || !terrain_is_ready(terrain))
        return TERRAIN_ERR_ARG;

    size_t cells = terrain_cells(terrain);
    size_t vertex_count = terrain->grid * terrain->grid;
    size_t index_count = cells * cells * (size_t)TERRAIN_CELL_INDICES;
    out_cpu->vertices = calloc(vertex_count, sizeof(mesh_vertex_t));
    out_cpu->indices = calloc(index_count, sizeof(uint32_t));
    if (out_cpu->vertices == NULL || out_cpu->indices == NULL) {
        mesh_cpu_deinit(out_cpu);
        return TERRAIN_ERR_ALLOC;
    }
    out_cpu->vertex_count = vertex_count;
    out_cpu->index_count = index_count;
    terrain_write_vertices(terrain, out_cpu->vertices);
    terrain_write_indices(terrain, out_cpu->indices);
    /* Kept in a variable so the check still compiles when asserts are off. */
    bool faces_up = terrain_first_normal_y(out_cpu) > TERRAIN_NORMAL_EPS;

    assert(faces_up);
    (void)faces_up;
    return TERRAIN_OK;
}

static terrain_status_t terrain_alloc(terrain_t *terrain, size_t grid, float cell_m)
{
    assert(terrain != NULL);
    assert(cell_m > 0.0f);
    *terrain = (terrain_t){ .height_m = NULL };
    if (grid < (size_t)TERRAIN_MIN_GRID || grid > (size_t)TERRAIN_MAX_GRID)
        return TERRAIN_ERR_LIMIT;

    terrain->height_m = calloc(grid * grid, sizeof(float));
    if (terrain->height_m == NULL)
        return TERRAIN_ERR_ALLOC;
    terrain->grid = grid;
    terrain->cell_m = cell_m;
    return TERRAIN_OK;
}

static terrain_status_t terrain_decode(terrain_image_t *out_image, const char *path)
{
    int width = 0;
    int height = 0;
    int channels = 0;

    stbi_set_flip_vertically_on_load(1);
    unsigned char *pixels = stbi_load(path, &width, &height, &channels, TERRAIN_IMAGE_CHANNELS);
    if (pixels == NULL)
        return TERRAIN_ERR_FILE;
    if (width != height || width < TERRAIN_MIN_GRID || width > TERRAIN_MAX_GRID) {
        stbi_image_free(pixels);
        return TERRAIN_ERR_LIMIT;
    }
    out_image->pixels = pixels;
    out_image->side = (size_t)width;
    return TERRAIN_OK;
}

static bool terrain_is_ready(const terrain_t *terrain)
{
    return terrain != NULL && terrain->height_m != NULL;
}

static size_t terrain_cells(const terrain_t *terrain)
{
    assert(terrain->grid >= (size_t)TERRAIN_MIN_GRID);
    return terrain->grid - 1;
}

static float terrain_half_m(const terrain_t *terrain)
{
    return (float)terrain_cells(terrain) * terrain->cell_m * TERRAIN_HALF;
}

static bool terrain_contains(const terrain_t *terrain, float x_m, float z_m)
{
    float half = terrain_half_m(terrain);

    if (x_m < -half || x_m > half)
        return false;
    return z_m >= -half && z_m <= half;
}

static bool terrain_is_query_valid(const terrain_t *terrain, const float *out_height_m,
                                   float x_m, float z_m)
{
    return out_height_m != NULL && terrain_is_ready(terrain) && isfinite(x_m) && isfinite(z_m);
}

static terrain_cell_t terrain_find_cell(const terrain_t *terrain, float x_m, float z_m)
{
    assert(terrain_is_ready(terrain));
    assert(terrain_contains(terrain, x_m, z_m));
    size_t last = terrain_cells(terrain);
    float gx = terrain_grid_coord(terrain, x_m);
    float gz = terrain_grid_coord(terrain, z_m);
    size_t x0 = (size_t)gx;
    size_t z0 = (size_t)gz;
    size_t x1 = x0 < last ? x0 + 1 : x0;
    size_t z1 = z0 < last ? z0 + 1 : z0;
    return (terrain_cell_t){
        .h00 = terrain_sample(terrain, x0, z0),
        .h10 = terrain_sample(terrain, x1, z0),
        .h01 = terrain_sample(terrain, x0, z1),
        .h11 = terrain_sample(terrain, x1, z1),
        .tx = gx - (float)x0,
        .tz = gz - (float)z0
    };
}

static float terrain_bilinear_height(terrain_cell_t cell)
{
    assert(cell.tx >= 0 && cell.tx <= 1);
    assert(cell.tz >= 0 && cell.tz <= 1);
    float near_m = cell.h00 * (1 - cell.tx) + cell.h10 * cell.tx;
    float far_m = cell.h01 * (1 - cell.tx) + cell.h11 * cell.tx;
    return near_m * (1 - cell.tz) + far_m * cell.tz;
}

static float terrain_triangle_height(terrain_cell_t cell)
{
    assert(cell.tx >= 0 && cell.tx <= 1);
    assert(cell.tz >= 0 && cell.tz <= 1);
    /* The 00-11 diagonal selects one off-diagonal corner. Differences keep flats exact. */
    float diagonal_m = cell.h11 - cell.h00;
    if (cell.tx > cell.tz)
        return cell.h00 + (cell.h10 - cell.h00) * (cell.tx - cell.tz) + diagonal_m * cell.tz;
    return cell.h00 + (cell.h01 - cell.h00) * (cell.tz - cell.tx) + diagonal_m * cell.tx;
}

static float terrain_grid_coord(const terrain_t *terrain, float meters)
{
    float coord = (meters + terrain_half_m(terrain)) / terrain->cell_m;

    return vec_clampf(coord, 0.0f, (float)terrain_cells(terrain));
}

static float terrain_sample(const terrain_t *terrain, size_t ix, size_t iz)
{
    assert(terrain != NULL);
    assert(ix < terrain->grid);
    assert(iz < terrain->grid);
    return terrain->height_m[iz * terrain->grid + ix];
}

static void terrain_write_vertices(const terrain_t *terrain, mesh_vertex_t *vertices)
{
    size_t grid = terrain->grid;

    assert(vertices != NULL);
    assert(grid <= (size_t)TERRAIN_MAX_GRID);
    for (size_t idx = 0; idx < grid * grid; idx++)
        vertices[idx] = terrain_make_vertex(terrain, idx % grid, idx / grid);
}

static mesh_vertex_t terrain_make_vertex(const terrain_t *terrain, size_t ix, size_t iz)
{
    float cells = (float)terrain_cells(terrain);
    float x = -terrain_half_m(terrain) + (float)ix * terrain->cell_m;
    float z = -terrain_half_m(terrain) + (float)iz * terrain->cell_m;
    vec3_t normal = vec_up();

    assert(ix < terrain->grid);
    assert(iz < terrain->grid);
    if (terrain_normal(terrain, &normal, x, z) != TERRAIN_OK)
        normal = vec_up();
    return (mesh_vertex_t){
        .px = x, .py = terrain_sample(terrain, ix, iz), .pz = z,
        .nx = normal.x, .ny = normal.y, .nz = normal.z,
        .u = (float)ix / cells, .v = (float)iz / cells
    };
}

static void terrain_write_indices(const terrain_t *terrain, uint32_t *indices)
{
    size_t cells = terrain_cells(terrain);
    uint32_t row = (uint32_t)terrain->grid;

    assert(indices != NULL);
    assert(cells < (size_t)TERRAIN_MAX_GRID);
    for (size_t cell = 0; cell < cells * cells; cell++) {
        uint32_t i00 = (uint32_t)((cell / cells) * terrain->grid + cell % cells);

        terrain_write_cell(&indices[cell * (size_t)TERRAIN_CELL_INDICES], i00, row);
    }
}

static void terrain_write_cell(uint32_t *indices, uint32_t i00, uint32_t row)
{
    const uint32_t corners[TERRAIN_CELL_INDICES] = {
        i00, i00 + row, i00 + row + 1,
        i00, i00 + row + 1, i00 + 1
    };

    assert(indices != NULL);
    memcpy(indices, corners, sizeof(corners));
}

static float terrain_first_normal_y(const mesh_cpu_t *cpu)
{
    mesh_vertex_t a = cpu->vertices[cpu->indices[0]];
    mesh_vertex_t b = cpu->vertices[cpu->indices[1]];
    mesh_vertex_t c = cpu->vertices[cpu->indices[2]];
    vec3_t ab = vec_make(b.px - a.px, b.py - a.py, b.pz - a.pz);
    vec3_t ac = vec_make(c.px - a.px, c.py - a.py, c.pz - a.pz);

    return vec_cross(ab, ac).y;
}
