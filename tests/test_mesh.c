/* test_mesh.c: OBJ parsing, corner deduplication and optional tangent frames. */

#include <float.h>
#include <math.h>
#include <string.h>

#include "nn3d/mesh.h"
#include "nn3d/path.h"
#include "test.h"

enum {
    MESH_TEST_QUAD_VERTICES = 4,
    MESH_TEST_QUAD_INDICES = 6,
    MESH_TEST_LONG_LINE = 400,
    MESH_TEST_CASES = 11
};

static const char MESH_TEST_HEADER[] =
    "# unit quad in the XZ plane\n"
    "v 0 0 0\nv 1 0 0\nv 1 0 1\nv 0 0 1\nv 0.5 0 2\n"
    "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
    "vn 0 1 0\n";

/* One OBJ body appended to the shared header and the status it must give. */
typedef struct {
    const char *file;
    const char *faces;
    mesh_status_t expect;
    const char *name;
} mesh_case_t;

static const mesh_case_t MESH_TEST_CASE_TABLE[MESH_TEST_CASES] = {
    { "nn3d_test_quad.obj", "f 1/1/1 2/2/1 3/3/1 4/4/1\n", MESH_OK, "quad parses" },
    { "nn3d_test_ngon.obj", "f 1/1/1 2/2/1 3/3/1 4/4/1 5/1/1\n", MESH_ERR_PARSE,
      "five corners are rejected, not truncated" },
    { "nn3d_test_range.obj", "f 1/1/1 2/2/1 9/3/1\n", MESH_ERR_PARSE,
      "out-of-range index is rejected" },
    { "positions.obj", "f 1 2 3\n", MESH_OK, "position-only triangle" },
    { "normals.obj", "f 1//1 2//1 3//1\n", MESH_OK, "normal without UV" },
    { "flat_quad.obj", "f 1 2 3 4\n", MESH_OK, "triangulate position-only quad" },
    { "degenerate.obj", "f 1 1 1\n", MESH_ERR_PARSE, "cannot generate degenerate normal" },
    { "bad_position.obj", "f 1 2 9\n", MESH_ERR_PARSE, "missing position for flat face" },
    { "bad_normal.obj", "f 1//2 2//1 3//1\n", MESH_ERR_PARSE, "missing explicit normal" },
    { "bad_uv.obj", "f 1/5 2 3\n", MESH_ERR_PARSE, "missing explicit UV" },
    { "nn3d_test_empty.obj", "", MESH_ERR_PARSE, "a file with no face is rejected" }
};

/* Writes the header plus faces under dir and parses it into out_cpu. */
static mesh_status_t test_mesh_parse(mesh_cpu_t *out_cpu, const char *dir, const char *file,
                                     const char *faces);

/* Each table case yields its expected status. */
static void test_mesh_cases(const char *dir);

/* A quad becomes two triangles sharing four vertices. */
static void test_mesh_quad(const char *dir);

/* A line longer than the parser's buffer is a limit error. */
static void test_mesh_long_line(const char *dir);

/* Exercises exact buffer boundaries independently of the filesystem. */
static void test_mesh_buffer(void);

/* Checks the last allowed line and line count, with and without a final newline. */
static void test_mesh_buffer_limits(void);

/* Missing files and NULL arguments. */
static void test_mesh_errors(void);

/* Missing attributes are generated independently for each corner. */
static void test_mesh_optional(const char *dir);

/* The tangent follows the U derivative, including on mirrored and tiny UV charts. */
static void test_mesh_tangents(void);

/* A singular UV face contributes nothing. Isolated vertices get perpendiculars. */
static void test_mesh_degenerate_uv(void);

/* Failures must leave the caller's tangent buffer alone. */
static void test_mesh_tangent_errors(void);

void test_mesh_run(const char *dir)
{
    mesh_vertex_t vertices[] = {{.px = 1}, {.py = -3, .pz = 4}};
    mesh_cpu_t cpu = {.vertices = vertices, .vertex_count = 2};
    test_check(test_near(mesh_radius(&cpu), 5), "radius covers the farthest vertex");
    test_check(mesh_radius(NULL) == 0, "missing mesh has no extent");
    test_mesh_cases(dir);
    test_mesh_quad(dir);
    test_mesh_optional(dir);
    test_mesh_long_line(dir);
    test_mesh_errors();
    test_mesh_buffer();
    test_mesh_buffer_limits();
    test_mesh_tangents();
    test_mesh_degenerate_uv();
    test_mesh_tangent_errors();
}

static mesh_status_t test_mesh_parse(mesh_cpu_t *out_cpu, const char *dir, const char *file,
                                     const char *faces)
{
    char path[PATH_BYTES];
    char text[sizeof(MESH_TEST_HEADER) + MESH_TEST_LONG_LINE + PATH_BYTES];

    if (strlen(faces) >= (size_t)MESH_TEST_LONG_LINE + (size_t)PATH_BYTES)
        return MESH_ERR_ARG;
    strcpy(text, MESH_TEST_HEADER);
    strcat(text, faces);
    if (!test_path(path, dir, file) || !test_write_text(path, text))
        return MESH_ERR_FILE;
    return mesh_cpu_parse_obj(out_cpu, path);
}

static void test_mesh_cases(const char *dir)
{
    for (size_t idx = 0; idx < (size_t)MESH_TEST_CASES; idx++) {
        mesh_case_t item = MESH_TEST_CASE_TABLE[idx];
        mesh_cpu_t cpu = { .vertices = NULL, .indices = NULL };

        test_check(test_mesh_parse(&cpu, dir, item.file, item.faces) == item.expect, item.name);
        mesh_cpu_deinit(&cpu);
    }
}

static void test_mesh_quad(const char *dir)
{
    mesh_cpu_t cpu = { .vertices = NULL, .indices = NULL };
    mesh_case_t quad = MESH_TEST_CASE_TABLE[0];

    if (test_check(test_mesh_parse(&cpu, dir, quad.file, quad.faces) == MESH_OK, "quad again")) {
        test_check(cpu.vertex_count == (size_t)MESH_TEST_QUAD_VERTICES, "quad corners are shared");
        test_check(cpu.index_count == (size_t)MESH_TEST_QUAD_INDICES, "quad is two triangles");
        test_check(test_near(cpu.vertices[0].ny, 1.0f), "normal is carried");
        test_check(test_near(cpu.vertices[2].u, 1.0f), "uv is carried");
    }
    mesh_cpu_deinit(&cpu);
    test_check(cpu.vertices == NULL && cpu.vertex_count == 0, "destroy empties the mesh");
    test_check(!mesh_is_live(mesh_empty()), "empty handle is not live");
}

static void test_mesh_long_line(const char *dir)
{
    char faces[MESH_TEST_LONG_LINE + PATH_BYTES];
    mesh_cpu_t cpu = { .vertices = NULL, .indices = NULL };

    memset(faces, ' ', (size_t)MESH_TEST_LONG_LINE);
    strcpy(faces + MESH_TEST_LONG_LINE, "\nf 1/1/1 2/2/1 3/3/1\n");
    faces[0] = '#';
    test_check(test_mesh_parse(&cpu, dir, "nn3d_test_long.obj", faces) == MESH_ERR_LIMIT,
               "an over-long line is a limit error");
    mesh_cpu_deinit(&cpu);
}

static void test_mesh_errors(void)
{
    mesh_cpu_t cpu = { .vertices = NULL, .indices = NULL };

    test_check(mesh_cpu_parse_obj(&cpu, "no-such-file.obj") == MESH_ERR_FILE, "missing obj");
    test_check(mesh_cpu_parse_obj(NULL, "x.obj") == MESH_ERR_ARG, "parse null out");
    test_check(mesh_cpu_parse_obj(&cpu, NULL) == MESH_ERR_ARG, "parse null path");
}

static void test_mesh_optional(const char *dir)
{
    mesh_cpu_t cpu = {0};
    mesh_status_t status = test_mesh_parse(&cpu, dir, "optional.obj", "f 1 2/2 3//1\n");
    if (test_check(status == MESH_OK, "mixed optional attributes")) {
        test_check(test_near(cpu.vertices[0].ny, -1), "flat normal follows winding");
        test_check(test_near(cpu.vertices[0].u, 0) && test_near(cpu.vertices[0].v, 0),
                   "default UV is zero");
        test_check(test_near(cpu.vertices[1].u, 1), "explicit UV kept");
        test_check(test_near(cpu.vertices[2].ny, 1), "explicit normal kept");
    }
    mesh_cpu_deinit(&cpu);
    test_check(test_mesh_parse(&cpu, dir, "bad.obj", "f 1/ 2 3\n") == MESH_ERR_PARSE,
               "dangling slash rejected");
    mesh_cpu_deinit(&cpu);
}

static void test_mesh_buffer(void)
{
    static const char triangle[] = "v 0 0 0\r\nv 1 0 0\nv 0 1 0\nf 1 2 3";
    uint8_t bytes[sizeof(triangle)]; /* Poison just beyond the span passed to the parser. */
    memcpy(bytes, triangle, sizeof(triangle) - 1);
    bytes[sizeof(bytes) - 1] = 'x';
    mesh_cpu_t cpu = {0};
    test_check(mesh_cpu_parse_obj_buffer(&cpu, bytes, sizeof(bytes) - 1) == MESH_OK &&
               cpu.index_count == 3 && cpu.vertex_count == 3, "unterminated OBJ byte span");
    mesh_cpu_deinit(&cpu);
    test_check(mesh_cpu_parse_obj_buffer(&cpu, bytes, sizeof(bytes)) == MESH_ERR_PARSE,
               "include final invalid face character");
    bytes[sizeof(bytes) - 1] = 0;
    test_check(mesh_cpu_parse_obj_buffer(&cpu, bytes, sizeof(bytes)) == MESH_ERR_PARSE,
               "embedded NUL is not an implicit end of input");
    test_check(mesh_cpu_parse_obj_buffer(&cpu, NULL, 0) == MESH_ERR_PARSE &&
               mesh_cpu_parse_obj_buffer(&cpu, NULL, 1) == MESH_ERR_ARG &&
               mesh_cpu_parse_obj_buffer(NULL, bytes, sizeof(bytes)) == MESH_ERR_ARG,
               "empty and missing OBJ inputs");
    mesh_cpu_deinit(&cpu);
}

static void test_mesh_buffer_limits(void)
{
    enum { TEXT_LIMIT = 254, LINE_LIMIT = 20000, TRIANGLE_LINES = 4 };
    static const char triangle[] = "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    size_t prefix = sizeof(triangle) - 1;
    static uint8_t bytes[sizeof(triangle) + LINE_LIMIT];
    memcpy(bytes, triangle, prefix);
    memset(bytes + prefix, '#', TEXT_LIMIT + 1);
    mesh_cpu_t cpu = {0};
    test_check(mesh_cpu_parse_obj_buffer(&cpu, bytes, prefix + TEXT_LIMIT) == MESH_OK,
               "longest final OBJ line without newline");
    mesh_cpu_deinit(&cpu);
    test_check(mesh_cpu_parse_obj_buffer(&cpu, bytes, prefix + TEXT_LIMIT + 1) == MESH_ERR_LIMIT,
               "one more byte exceeds OBJ line limit");
    bytes[prefix + TEXT_LIMIT] = '\n';
    test_check(mesh_cpu_parse_obj_buffer(&cpu, bytes, prefix + TEXT_LIMIT + 1) == MESH_OK,
               "longest OBJ line with newline");
    mesh_cpu_deinit(&cpu);
    size_t blanks = LINE_LIMIT - TRIANGLE_LINES;
    memset(bytes + prefix, '\n', blanks + 1);
    test_check(mesh_cpu_parse_obj_buffer(&cpu, bytes, prefix + blanks) == MESH_OK,
               "exactly the OBJ line-count limit");
    mesh_cpu_deinit(&cpu);
    test_check(mesh_cpu_parse_obj_buffer(&cpu, bytes, prefix + blanks + 1) == MESH_ERR_LIMIT,
               "reject one extra OBJ line");
    mesh_cpu_deinit(&cpu);
}

static void test_mesh_tangents(void)
{
    mesh_vertex_t vertices[] = {
        {0, 0, 0, 0, 0, 1, 0, 0}, {1, 0, 0, 0, 0, 1, 1, 0},
        {1, 1, 0, 0, 0, 1, 1, 1}, {0, 1, 0, 0, 0, 1, 0, 1}
    };
    uint32_t indices[] = {0, 1, 2, 0, 2, 3};
    mesh_cpu_t cpu = {vertices, indices, MESH_TEST_QUAD_VERTICES, MESH_TEST_QUAD_INDICES};
    mesh_tangent_t out[MESH_TEST_QUAD_VERTICES];
    const float widths[] = {1, -1, FLT_MIN};
    for (size_t j = 0; j < sizeof(widths) / sizeof(widths[0]); j++) {
        vertices[1].u = widths[j];
        vertices[2].u = widths[j];
        float expected = widths[j] < 0 ? -1.0f : 1.0f;
        if (!test_check(mesh_cpu_tangents(&cpu, out, cpu.vertex_count) == MESH_OK,
                        "quad tangent generation"))
            return;
        for (size_t i = 0; i < cpu.vertex_count; i++) {
            test_check(out[i].x == expected && out[i].y == 0 && out[i].z == 0,
                       "tangent follows increasing U");
            test_check(out[i].w == expected, "mirrored U flips handedness");
        }
    }
}

static void test_mesh_degenerate_uv(void)
{
    mesh_vertex_t vertices[] = {
        {0, 0, 0, 1, 0, 1, 0, 0}, {1, 0, 0, 1, 0, 1, 1, 0},
        {1, 1, 0, 1, 0, 1, 1, 1}, {0, 1, 0, 0, 1, 0, 0, 0}
    };
    uint32_t indices[] = {0, 1, 2, 0, 2, 3};
    mesh_cpu_t cpu = {vertices, indices, MESH_TEST_QUAD_VERTICES, MESH_TEST_QUAD_INDICES};
    mesh_tangent_t out[MESH_TEST_QUAD_VERTICES];
    const float epsilon = 1e-6f;
    if (!test_check(mesh_cpu_tangents(&cpu, out, cpu.vertex_count) == MESH_OK,
                    "singular UV face beside valid face"))
        return;
    test_check(out[0].x > 0 && out[0].z < 0 && out[0].w == 1,
               "shared vertex keeps the valid face direction");
    for (size_t i = 0; i < cpu.vertex_count; i++) {
        vec3_t n = vec_make(vertices[i].nx, vertices[i].ny, vertices[i].nz);
        vec3_t t = vec_make(out[i].x, out[i].y, out[i].z);
        test_check(fabsf(vec_dot(n, t)) < epsilon, "tangent perpendicular to nonunit normal");
        test_check(fabsf(vec_length(t) - 1) < epsilon && fabsf(out[i].w) == 1,
                   "finite unit tangent and sign on singular UVs");
    }
}

static void test_mesh_tangent_errors(void)
{
    mesh_vertex_t vertices[] = {{.nz = 1}, {.px = 1, .nz = 1}, {.py = 1, .nz = 1}};
    uint32_t indices[] = {0, 1, 2};
    mesh_cpu_t cpu = {vertices, indices, 3, 3};
    mesh_tangent_t out[3] = {{.w = 7}};
    mesh_tangent_t before[3];
    memcpy(before, out, sizeof(out));
    test_check(mesh_cpu_tangents(NULL, out, 3) == MESH_ERR_ARG &&
               mesh_cpu_tangents(&cpu, NULL, 3) == MESH_ERR_ARG, "missing tangent arguments");
    test_check(mesh_cpu_tangents(&cpu, out, 2) == MESH_ERR_LIMIT, "short tangent buffer");
    cpu.index_count = SIZE_MAX;
    test_check(mesh_cpu_tangents(&cpu, out, 3) == MESH_ERR_LIMIT, "impossible index array");
    cpu.index_count = 2;
    test_check(mesh_cpu_tangents(&cpu, out, 3) == MESH_ERR_ARG, "incomplete triangle");
    cpu.index_count = 3;
    indices[2] = 3;
    test_check(mesh_cpu_tangents(&cpu, out, 3) == MESH_ERR_ARG, "invalid tangent index");
    indices[2] = 2;
    vertices[2].u = NAN;
    test_check(mesh_cpu_tangents(&cpu, out, 3) == MESH_ERR_ARG, "nonfinite tangent input");
    vertices[2].u = 0;
    vertices[2].nz = 0;
    test_check(mesh_cpu_tangents(&cpu, out, 3) == MESH_ERR_ARG, "zero normal");
    test_check(memcmp(before, out, sizeof(out)) == 0, "tangent output unchanged on failure");
}
