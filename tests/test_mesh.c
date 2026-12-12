/* test_mesh.c: OBJ parsing, corner deduplication, and its failure statuses. */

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

/* Sharing a position must preserve seams, explicit normals and first-use order. */
static void test_mesh_variants(const char *dir);

void test_mesh_run(const char *dir)
{
    mesh_vertex_t vertices[] = {{.px = 1}, {.py = -3, .pz = 4}};
    mesh_cpu_t cpu = {.vertices = vertices, .vertex_count = 2};
    test_check(test_near(mesh_radius(&cpu), 5), "radius covers the farthest vertex");
    test_check(mesh_radius(NULL) == 0, "missing mesh has no extent");
    test_mesh_cases(dir);
    test_mesh_quad(dir);
    test_mesh_optional(dir);
    test_mesh_variants(dir);
    test_mesh_long_line(dir);
    test_mesh_errors();
    test_mesh_buffer();
    test_mesh_buffer_limits();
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

static void test_mesh_variants(const char *dir)
{
    static const char faces[] =
        "vn 0 -1 0\n"
        "f 1/1/1 2/2/1 3/3/1\n"
        "f 1/2/1 1/1/2 1//1\n"
        "f 1/1/1 1/2/1 1/1/2\n"
        "f 1 2 3\n"
        "f 1 2 3\n"
        "f 1//1 2/2/1 3/3/1\n";
    static const uint32_t expected[] = {
        0, 1, 2, 3, 4, 5, 0, 3, 4, 6, 7, 8, 9, 10, 11, 5, 1, 2
    };
    mesh_cpu_t cpu = {0};
    mesh_status_t status = test_mesh_parse(&cpu, dir, "variants.obj", faces);
    if (test_check(status == MESH_OK, "parse repeated corner variants")) {
        test_check(cpu.vertex_count == 12, "separate UV, normal and flat face variants");
        test_check(cpu.index_count == sizeof(expected) / sizeof(expected[0]) &&
                   memcmp(cpu.indices, expected, sizeof(expected)) == 0,
                   "reuse previous variants in first-use order");
    }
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
