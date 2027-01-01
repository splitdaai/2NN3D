/* test_mesh.c: OBJ parsing, corner deduplication and tangent frames. */

#include <float.h>
#include <math.h>
#include <string.h>

#include "../src/core/mesh_stream_internal.h"
#include "../src/meshlets.h"
#include "nn3d/mesh.h"
#include "nn3d/mesh_batch.h"
#include "nn3d/mesh_cache.h"
#include "nn3d/path.h"
#include "test.h"

enum {
    MESH_TEST_QUAD_VERTICES = 4,
    MESH_TEST_QUAD_INDICES = 6,
    MESH_TEST_LONG_LINE = 400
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

static const mesh_case_t MESH_TEST_CASE_TABLE[] = {
    { "nn3d_test_quad.obj", "f 1/1/1 2/2/1 3/3/1 4/4/1\n", MESH_OK, "quad parses" },
    { "nn3d_test_ngon.obj", "f 1/1/1 2/2/1 3/3/1 4/4/1 5/1/1\n", MESH_ERR_PARSE,
      "five corners are rejected, not truncated" },
    { "nn3d_test_range.obj", "f 1/1/1 2/2/1 9/3/1\n", MESH_ERR_PARSE,
      "out-of-range index is rejected" },
    { .file = "spaced.obj", .faces = "f  \t1 2\t3  4\t # ignored fifth corner 5\r\n",
      .expect = MESH_OK, .name = "whitespace and comments after a complete quad" },
    { .file = "short.obj", .faces = "f 1 2 # 3\n",
      .expect = MESH_ERR_PARSE, .name = "a comment cannot supply the third corner" },
    { .file = "joined.obj", .faces = "f 1 2 3//1#tail\n",
      .expect = MESH_ERR_PARSE, .name = "a comment needs a token boundary" },
    { .file = "missing.obj", .faces = "f 1 2 3/3/ 4\n",
      .expect = MESH_ERR_PARSE, .name = "a fourth corner cannot complete the third" },
    { "positions.obj", "f 1 2 3\n", MESH_OK, "position-only triangle" },
    { "normals.obj", "f 1//1 2//1 3//1\n", MESH_OK, "normal without UV" },
    { "flat_quad.obj", "f 1 2 3 4\n", MESH_OK, "triangulate position-only quad" },
    { "degenerate.obj", "f 1 1 1\n", MESH_ERR_PARSE, "cannot generate degenerate normal" },
    { "short_position.obj", "v 1 2\nf 1 2 3\n", MESH_ERR_PARSE, "position needs Z" },
    { "short_normal.obj", "vn 0 1\nf 1 2 3\n", MESH_ERR_PARSE, "normal needs Z" },
    { "bad_position.obj", "f 1 2 9\n", MESH_ERR_PARSE, "missing position for flat face" },
    { "bad_normal.obj", "f 1//2 2//1 3//1\n", MESH_ERR_PARSE, "missing explicit normal" },
    { "zero_normal.obj", "vn 0 0 0\nf 1//2 2//2 3//2\n", MESH_ERR_PARSE,
      "zero authored normal cannot define a tangent frame" },
    { "bad_uv.obj", "f 1/5 2 3\n", MESH_ERR_PARSE, "missing explicit UV" },
    { "uv_suffix.obj", "f 1/2x 2 3\n", MESH_ERR_PARSE, "unexpected text after UV index" },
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

/* Check the tangent direction and orientation on one parameterized quad. */
static void test_mesh_check_quad(mesh_cpu_t *cpu, float width);

/* The tangent follows the U derivative, including on mirrored and tiny UV charts. */
static void test_mesh_tangents(void);

/* A singular UV face contributes nothing. Isolated vertices get perpendiculars. */
static void test_mesh_degenerate_uv(mesh_cpu_t *cpu);

/* Failures must leave the caller's tangent buffer alone. */
static void test_mesh_tangent_errors(void);

/* Only demand visible levels and hold a resident substitute while loading. */
static void test_mesh_pages(void);

/* Check cache storage boundaries and preserve resident meshes on failed admissions. */
static void test_mesh_cache(void);

/* Invalid payloads leave an empty cache uncharged. */
static void test_mesh_payloads(mesh_cache_t *cache, mesh_t mesh);

/* Group static parts without crossing a surface change or merging UV seams. */
static void test_mesh_batch(void);

/* Preserve the normal matrix, tangent orientation and triangle winding under a reflection. */
static void test_mesh_batch_transform(void);

/* A bad part midway through the run cannot publish a partial batch. */
static void test_mesh_batch_errors(void);

/* Check partial meshlets at clip boundaries, including reflected coordinates. */
static void test_meshlet_visibility(void);

/* Check triangles straddling the eye plane, including a reflection and large clip values. */
static void test_meshlet_crossing(void);

/* Multiple draws must still stop at the final triangle of a short meshlet. */
static void test_meshlet_tail(void);

/* Keep the larger hidden gap when only two intervals are affordable. */
static void test_meshlet_gaps(void);

/* Preserve a near-plane box when large coordinates cancel in clip space. */
static void test_meshlet_rounding(void);

/* A full draw budget can retain extra triangles but never drop a visible range. */
static void test_meshlet_budget(void);

/* Reject invalid geometry without leaking or publishing the partial partition. */
static void test_meshlet_errors(void);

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
    test_mesh_pages();
    test_mesh_tangents();
    test_mesh_tangent_errors();
    test_mesh_cache();
    test_mesh_batch();
    test_mesh_batch_transform();
    test_mesh_batch_errors();
    test_meshlet_visibility();
    test_meshlet_crossing();
    test_meshlet_tail();
    test_meshlet_gaps();
    test_meshlet_rounding();
    test_meshlet_budget();
    test_meshlet_errors();
}

static void test_mesh_pages(void)
{
    mesh_slot_t slots[2] = {0};
    mesh_page_t pages[2] = {0};
    mesh_cache_t cache = {0};
    mesh_t mesh = {.vao = 1, .index_count = 3, .radius_m = 1};
    if (!test_check(mesh_cache_init(&cache, slots, 2, 8) == MESH_OK &&
                    mesh_cache_admit(&cache, 1, mesh, 4) == MESH_OK, "resident second page"))
        return;
    scene_detail_t detail = {
        .count = 2, .cache = &cache, .radius_m = 4, .max_error_px = 1,
        .levels = {{.slot = 0, .error_m = 0.1f}, {.slot = 1, .error_m = 0.3f}}
    };
    test_check(mesh_page_request(pages, &detail, SCENE_MAX_LODS) == MESH_OK &&
               !pages[0].wanted && !pages[1].keep, "culled node has no requests");
    test_check(mesh_page_request(pages, &detail, 0) == MESH_OK && pages[0].wanted &&
               !pages[1].wanted && pages[1].keep, "hold resident detail during promotion");
    detail.radius_m = 2;
    test_check(mesh_page_request(pages, &detail, 0) == MESH_OK && pages[0].radius_m == 2,
               "shared page must fit the smallest requested bound");
    pages[0].failed = true;
    test_check(mesh_page_request(pages, &detail, 0) == MESH_OK && pages[1].wanted,
               "failed finest level promotes the next eligible page");
    detail.levels[1].slot = cache.count;
    test_check(mesh_page_request(pages, &detail, 1) == MESH_ERR_ARG,
               "invalid slot rejected before touching page table");
}

static void test_mesh_cache(void)
{
    mesh_t mesh = {.vao = 1, .index_count = 3, .radius_m = 1};
    mesh_slot_t stale = {.mesh = mesh, .bytes = 1};
    mesh_slot_t slots[] = {stale, stale, {.mesh = mesh}}; /* Sentinel beyond the two slots. */
    mesh_cache_t cache = {0};
    test_check(mesh_cache_init(NULL, slots, 2, 8) == MESH_ERR_ARG, "missing cache");
    test_check(mesh_cache_init(&cache, NULL, 2, 8) == MESH_ERR_ARG, "missing slots");
    test_check(mesh_cache_init(&cache, slots, 0, 8) == MESH_ERR_ARG, "zero slots");
    test_check(mesh_cache_init(&cache, slots, SIZE_MAX, 8) == MESH_ERR_ARG, "slot size overflow");
    if (!test_check(mesh_cache_init(&cache, slots, 2, 8) == MESH_OK, "mesh cache init"))
        return;
    test_check(!mesh_is_live(mesh_cache_get(&cache, 0)) && !mesh_is_live(mesh_cache_get(&cache, 1))
               && !slots[0].bytes && !slots[1].bytes && !cache.used_bytes, "clear old slots");
    test_check(!mesh_is_live(mesh_cache_get(&cache, cache.count)), "read past last slot");
    test_mesh_payloads(&cache, mesh);
    if (!test_check(mesh_cache_admit(&cache, 0, mesh, 4) == MESH_OK, "admit first mesh"))
        return;
    mesh_t other = {.vao = 2, .index_count = 6, .radius_m = 2};
    test_check(mesh_cache_admit(&cache, 0, other, 1) == MESH_ERR_ARG &&
               mesh_cache_get(&cache, 0).vao == mesh.vao && slots[0].bytes == 4 &&
               cache.used_bytes == 4, "occupied slot keeps its mesh and charge");
    cache.budget_bytes = 3;
    test_check(mesh_cache_admit(&cache, 1, other, 1) == MESH_ERR_LIMIT &&
               !mesh_is_live(mesh_cache_get(&cache, 1)) && cache.used_bytes == 4 &&
               mesh_cache_get(&cache, 0).vao == mesh.vao, "shrinking the budget cannot wrap");
}

static void test_mesh_payloads(mesh_cache_t *cache, mesh_t mesh)
{
    test_check(mesh_cache_admit(cache, cache->count, mesh, 1) == MESH_ERR_ARG,
               "admit past last slot");
    test_check(mesh_cache_admit(cache, 0, mesh, 0) == MESH_ERR_ARG, "zero payload");
    test_check(mesh_cache_admit(cache, 0, mesh_empty(), 1) == MESH_ERR_ARG, "empty mesh");
    mesh_t bad = mesh;
    bad.vao = 0;
    test_check(mesh_cache_admit(cache, 0, bad, 1) == MESH_ERR_ARG, "missing mesh handle");
    bad = mesh;
    bad.index_count = 0;
    test_check(mesh_cache_admit(cache, 0, bad, 1) == MESH_ERR_ARG, "missing mesh indices");
    bad = mesh;
    bad.radius_m = NAN;
    test_check(mesh_cache_admit(cache, 0, bad, 1) == MESH_ERR_ARG, "NaN mesh radius");
    bad.radius_m = -1;
    test_check(mesh_cache_admit(cache, 0, bad, 1) == MESH_ERR_ARG, "negative mesh radius");
    test_check(!cache->used_bytes && !mesh_is_live(mesh_cache_get(cache, 0)),
               "invalid payloads add no mesh or charge");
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
    size_t count = sizeof(MESH_TEST_CASE_TABLE) / sizeof(MESH_TEST_CASE_TABLE[0]);
    for (size_t idx = 0; idx < count; idx++) {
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
        test_check(cpu.vertices[0].tangent.x == 1 && cpu.vertices[0].tangent.w == -1,
                   "OBJ builder derives XZ tangent frames");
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

static void test_mesh_tangents(void)
{
    mesh_vertex_t vertices[] = {
        {.nz = 1}, {.px = 1, .nz = 1, .u = 1},
        {.px = 1, .py = 1, .nz = 1, .u = 1, .v = 1}, {.py = 1, .nz = 1, .v = 1}
    };
    uint32_t indices[] = {0, 1, 2, 0, 2, 3};
    mesh_cpu_t cpu = {
        .vertices = vertices, .indices = indices,
        .vertex_count = MESH_TEST_QUAD_VERTICES, .index_count = MESH_TEST_QUAD_INDICES
    };
    const float widths[] = {1, -1, FLT_MIN};
    for (size_t j = 0; j < sizeof(widths) / sizeof(widths[0]); j++)
        test_mesh_check_quad(&cpu, widths[j]);
    test_mesh_degenerate_uv(&cpu);
}

static void test_mesh_check_quad(mesh_cpu_t *cpu, float width)
{
    cpu->vertices[1].u = width;
    cpu->vertices[2].u = width;
    float expected = width < 0 ? -1.0f : 1.0f;
    if (!test_check(mesh_cpu_tangents(cpu) == MESH_OK, "quad tangent generation"))
        return;
    for (size_t i = 0; i < cpu->vertex_count; i++) {
        mesh_tangent_t tangent = cpu->vertices[i].tangent;
        test_check(tangent.x == expected && tangent.y == 0 && tangent.z == 0,
                   "tangent follows increasing U");
        test_check(tangent.w == expected, "mirrored U flips handedness");
    }
}

static void test_mesh_degenerate_uv(mesh_cpu_t *cpu)
{
    mesh_vertex_t *vertices = cpu->vertices;
    for (size_t i = 0; i < MESH_TRIANGLE_CORNERS; i++)
        vertices[i].nx = 1;
    /* The second face (0,2,3) is collinear in UVs up to float rounding. */
    vertices[0].u = 0.1f;
    vertices[0].v = 0.1f;
    vertices[1].u = 0.2f;
    vertices[1].v = 0.1f;
    vertices[2].u = 0.2f;
    vertices[2].v = 0.3f;
    vertices[3].u = 0.3f;
    vertices[3].v = 0.5f;
    if (!test_check(mesh_cpu_tangents(cpu) == MESH_OK, "singular face beside valid face"))
        return;
    mesh_tangent_t shared = vertices[0].tangent;
    vec3_t direction = vec_make(shared.x, shared.y, shared.z);
    test_check(test_near_vec(direction, vec_normalize(vec_make(1, 0, -1))) && shared.w == 1,
               "singular UVs contribute nothing at shared vertex");
    for (size_t i = 0; i < cpu->vertex_count; i++) {
        vec3_t normal = vec_make(vertices[i].nx, vertices[i].ny, vertices[i].nz);
        mesh_tangent_t frame = vertices[i].tangent;
        vec3_t tangent = vec_make(frame.x, frame.y, frame.z);
        test_check(test_near(vec_dot(normal, tangent), 0), "perpendicular to nonunit normal");
        test_check(test_near(vec_length(tangent), 1) && fabsf(frame.w) == 1,
                   "finite unit tangent and sign on singular UVs");
    }
}

static void test_mesh_tangent_errors(void)
{
    mesh_vertex_t vertices[] = {{.nz = 1}, {.px = 1, .nz = 1}, {.py = 1, .nz = 1}};
    uint32_t indices[] = {0, 1, 2};
    mesh_cpu_t cpu = {
        .vertices = vertices, .vertex_count = sizeof(vertices) / sizeof(vertices[0]),
        .indices = indices, .index_count = sizeof(indices) / sizeof(indices[0])
    };
    vertices[0].tangent.w = 7;
    test_check(mesh_cpu_tangents(NULL) == MESH_ERR_ARG, "missing tangent arguments");
    cpu.vertices = NULL;
    test_check(mesh_cpu_tangents(&cpu) == MESH_ERR_ARG, "missing vertex buffer");
    cpu.vertices = vertices;
    cpu.index_count = SIZE_MAX;
    test_check(mesh_cpu_tangents(&cpu) == MESH_ERR_LIMIT, "impossible index array");
    cpu.index_count = 2;
    test_check(mesh_cpu_tangents(&cpu) == MESH_ERR_ARG, "incomplete triangle");
    cpu.index_count = 3;
    indices[2] = 3;
    test_check(mesh_cpu_tangents(&cpu) == MESH_ERR_ARG, "invalid tangent index");
    indices[2] = 2;
    vertices[2].u = NAN;
    test_check(mesh_cpu_tangents(&cpu) == MESH_ERR_ARG, "nonfinite tangent input");
    vertices[2].u = 0;
    vertices[2].v = NAN;
    test_check(mesh_cpu_tangents(&cpu) == MESH_ERR_ARG, "nonfinite V coordinate");
    vertices[2].v = 0;
    vertices[2].nz = 0;
    test_check(mesh_cpu_tangents(&cpu) == MESH_ERR_ARG, "zero normal");
    test_check(vertices[0].tangent.w == 7, "tangent output unchanged on failure");
}

static void test_mesh_batch(void)
{
    scene_material_t material = scene_material_default();
    scene_material_t other = material;
    mesh_vertex_t points[] = {
        {.nz = 1}, {.px = 1, .nz = 1}, {.py = 1, .nz = 1}, {.nz = 1, .u = 1}
    };
    uint32_t a[] = {0, 1, 2};
    uint32_t b[] = {3, 2, 1};
    mesh_cpu_t first = {points, a, 4, 3};
    mesh_cpu_t second = {points, b, 4, 3};
    mesh_part_t base = {
        .mesh = &first, .material = &material, .texture = {.id = 1}, .local = mat_identity()
    };
    mesh_part_t parts[] = {base, base, base, base, base};
    parts[1].mesh = &second;
    parts[2].texture.id = 2;
    parts[3].texture.id = 2;
    parts[3].material = &other;
    mesh_cpu_t result = {0};
    size_t used = 0;
    if (!test_check(mesh_batch_next(&result, &used, parts, 5) == MESH_OK, "batch same surface"))
        return;
    uint32_t expected[] = {0, 1, 2, 3, 2, 1};
    test_check(used == 2 && result.index_count == 6 && result.vertex_count == 4 &&
               !memcmp(result.indices, expected, sizeof(expected)) &&
               result.vertices[3].u == 1, "texture boundary, stable indices and distinct UV seam");
    mesh_cpu_deinit(&result);
    test_check(mesh_batch_next(&result, &used, parts + 2, 3) == MESH_OK && used == 1,
               "different material identity splits a batch even with identical parameters");
    mesh_cpu_deinit(&result);
}

static void test_mesh_batch_transform(void)
{
    scene_material_t material = scene_material_default();
    mesh_vertex_t points[] = {
        {.px = 1, .ny = 1, .tangent = {1, 0, 0, 1}}, {.py = 1, .ny = 1}, {.pz = 1, .ny = 1}
    };
    uint32_t indices[] = {0, 1, 2};
    mesh_cpu_t mesh = {points, indices, 3, 3};
    mesh_part_t part = {
        .mesh = &mesh, .material = &material, .texture = {.id = 1},
        .local = mat_from_trs(vec_make(10, 2, 0), vec_make(0, 0, MAT_PI / 2), vec_make(-2, 4, 1))
    };
    mesh_cpu_t out = {0};
    size_t used = 0;
    if (!test_check(mesh_batch_next(&out, &used, &part, 1) == MESH_OK, "batch mirrored part"))
        return;
    mesh_vertex_t v = out.vertices[0];
    test_check(used == 1 && out.index_count == 3 && out.vertex_count == 3 &&
               !memcmp(out.indices, indices, sizeof(indices)) && points[0].px == 1 &&
               test_near(v.px, 10) && test_near(v.py, 0) && test_near(v.nx, -0.25f) &&
               test_near(v.ny, 0) && test_near(v.tangent.y, -2) && v.tangent.w == -1,
               "affine positions, inverse transpose normals, mirrored tangent and source order");
    mesh_cpu_deinit(&out);
}

static void test_mesh_batch_errors(void)
{
    scene_material_t material = scene_material_default();
    mesh_vertex_t points[] = {{.nz = 1}, {.px = 1, .nz = 1}, {.py = 1, .nz = 1}};
    uint32_t indices[] = {0, 1, 2};
    mesh_cpu_t mesh = {points, indices, 3, 3};
    mesh_part_t base = {
        .mesh = &mesh, .material = &material, .texture = {.id = 1}, .local = mat_identity()
    };
    mesh_part_t parts[] = {base, base};
    mesh_cpu_t out = {0};
    size_t used = 42;
    parts[1].local = mat_scale(vec_make(1, 0, 1));
    test_check(mesh_batch_next(&out, &used, parts, 2) == MESH_ERR_ARG, "reject singular part");
    parts[1].local = mat_identity();
    parts[1].local.m[3] = 0.5f;
    test_check(mesh_batch_next(&out, &used, parts, 2) == MESH_ERR_ARG, "reject projection");
    parts[1].local = mat_scale(vec_make(FLT_MAX, FLT_MAX, FLT_MAX));
    float normal[MAT_NORMAL_FLOATS];
    test_check(mat_normal(normal, MAT_NORMAL_FLOATS, parts[1].local) == MAT_ERR_DEGENERATE &&
               mesh_batch_next(&out, &used, parts, 2) == MESH_ERR_ARG, "reject overflow");
    parts[1].local = mat_identity();
    indices[2] = 3;
    test_check(mesh_batch_next(&out, &used, parts, 2) == MESH_ERR_ARG, "reject bad index");
    indices[2] = 2;
    material.blend = SCENE_BLENDED;
    test_check(mesh_batch_next(&out, &used, parts, 2) == MESH_ERR_ARG, "keep blend sorting");
    material.blend = SCENE_OPAQUE;
    test_check(mesh_batch_next(&out, &used, parts, SIZE_MAX) == MESH_ERR_LIMIT,
               "reject an unaddressable part array");
    mesh.index_count = SIZE_MAX;
    test_check(mesh_batch_next(&out, &used, parts, 2) == MESH_ERR_LIMIT, "reject huge counts");
    test_check(!out.vertices && !out.indices && !out.index_count && !out.vertex_count &&
               used == 42, "failed batch never publishes a partial result");
}

static void test_meshlet_visibility(void)
{
    mesh_vertex_t vertices[] = {{.px = -3}, {.px = 1}, {.px = 3}};
    uint32_t indices[2 * MESHLET_INDICES + MESH_TRIANGLE_CORNERS] = {0};
    size_t count = sizeof(indices) / sizeof(indices[0]);
    for (size_t i = MESHLET_INDICES; i < count; i++) {
        indices[i] = (uint32_t)(i / MESHLET_INDICES);
    }
    mesh_cpu_t cpu = {.vertices = vertices, .vertex_count = 3,
                      .indices = indices, .index_count = count};
    mesh_t mesh = {.index_count = (int32_t)count};
    if (!test_check(meshlet_create(&mesh.meshlets, &cpu, 1) == MESH_OK, "build rigid bounds"))
        return;
    meshlet_runs_t runs = meshlet_select(mesh, mat_identity());
    test_check(runs.count == 1 && runs.ranges[0].first == MESHLET_INDICES &&
               runs.ranges[0].end == 2 * MESHLET_INDICES, "keep triangle touching clip plane");
    mat4_t mirror = mat_scale(vec_make(-1, 1, 1));
    mirror = mat_replace_translation(mirror, vec_make(3, 0, 0));
    runs = meshlet_select(mesh, mirror);
    test_check(runs.count == 1 && runs.ranges[0].first == 2 * MESHLET_INDICES &&
               runs.ranges[0].end == count, "retain a short reflected final meshlet");
    mat4_t zoom = mat_scale(vec_make(0.25f, 1, 1));
    mesh.index_count = MESHLET_INDICES + MESH_TRIANGLE_CORNERS;
    runs = meshlet_select(mesh, zoom);
    test_check(runs.count == 1 && !runs.ranges[0].first &&
               runs.ranges[0].end == (uint32_t)mesh.index_count, "respect cropped index count");
    runs = meshlet_select(mesh, mat_translate(vec_make(0, 0, 2)));
    test_check(!runs.count, "reject an entire rigid mesh beyond the far plane");
    meshlet_destroy(mesh.meshlets);
}

static void test_meshlet_crossing(void)
{
    mesh_vertex_t vertices[] = {{.px = -5, .pz = -2}, {.px = 5, .pz = -2}, {.py = 5, .pz = 1}};
    uint32_t indices[] = {0, 1, 2};
    mesh_cpu_t cpu = {.vertices = vertices, .vertex_count = 3,
                      .indices = indices, .index_count = 3};
    mesh_t mesh = {.index_count = 3};
    mat4_t clip = {0};
    mat_perspective_t lens = {.fov_y_rad = 1, .aspect = 1, .near_m = 1, .far_m = 20};
    if (!test_check(mat_perspective(&clip, lens) == MAT_OK, "perspective clip volume") ||
        !test_check(meshlet_create(&mesh.meshlets, &cpu, 1) == MESH_OK, "crossing bounds"))
        return;
    mat4_t reflection = mat_scale(vec_make(-1, 1, 1));
    meshlet_runs_t runs = meshlet_select(mesh, mat_mul(clip, reflection));
    test_check(runs.count == 1, "keep intersecting triangles even if all vertices are outside");
    runs = meshlet_select(mesh, mat_mul(clip, mat_translate(vec_make(0, 0, 5))));
    test_check(runs.count == 0, "drop a triangle completely behind the eye");
    runs = meshlet_select(mesh, mat_translate(vec_make(0, FLT_MAX, 0)));
    test_check(runs.count == 1, "preserve geometry when float clipping can overflow");
    meshlet_destroy(mesh.meshlets);
}

static void test_meshlet_tail(void)
{
    enum { INDICES = MESHLET_INDICES + MESH_TRIANGLE_CORNERS };
    mesh_vertex_t vertices[] = {{.px = -1}, {.px = 1}, {.py = 1}};
    uint32_t indices[INDICES];
    for (uint32_t i = 0; i < INDICES; i++)
        indices[i] = i % MESH_TRIANGLE_CORNERS;
    mesh_cpu_t cpu = {.vertices = vertices, .vertex_count = 3,
                      .indices = indices, .index_count = INDICES};
    mesh_t mesh = {.index_count = INDICES};
    if (!test_check(meshlet_create(&mesh.meshlets, &cpu, 2) == MESH_OK, "short final meshlet"))
        return;
    meshlet_runs_t runs = meshlet_select(mesh, mat_identity());
    test_check(runs.count == 1 && runs.ranges[0].first == 0 && runs.ranges[0].end == INDICES,
               "adjacent visible meshlets end at the last index in the buffer");
    meshlet_destroy(mesh.meshlets);
}

static void test_meshlet_gaps(void)
{
    enum { INDICES = 6 * MESHLET_INDICES };
    mesh_vertex_t vertices[] = {{.px = 0}, {.px = 4}};
    const uint32_t hidden[] = {0, 1, 0, 1, 1, 0};
    uint32_t indices[INDICES];
    for (size_t i = 0; i < INDICES; i++)
        indices[i] = hidden[i / MESHLET_INDICES];
    mesh_cpu_t cpu = {.vertices = vertices, .vertex_count = 2,
                      .indices = indices, .index_count = INDICES};
    mesh_t mesh = {.index_count = INDICES};
    if (!test_check(meshlet_create(&mesh.meshlets, &cpu, 2) == MESH_OK, "unequal hidden gaps"))
        return;
    meshlet_runs_t runs = meshlet_select(mesh, mat_identity());
    test_check(runs.count == 2 && runs.ranges[0].first == 0 &&
               runs.ranges[0].end == 3 * MESHLET_INDICES &&
               runs.ranges[1].first == 5 * MESHLET_INDICES && runs.ranges[1].end == INDICES,
               "bridge one hidden meshlet and skip the two-meshlet gap");
    meshlet_destroy(mesh.meshlets);
}

static void test_meshlet_rounding(void)
{
    const float origin = 4096;
    float outside = nextafterf(origin + 1, FLT_MAX);
    mesh_vertex_t vertices[] = {
        {.px = outside, .py = origin}, {.px = outside + 1, .py = origin},
        {.px = outside, .py = origin - 1}
    };
    uint32_t indices[] = {0, 1, 2};
    mesh_cpu_t cpu = {.vertices = vertices, .vertex_count = 3,
                      .indices = indices, .index_count = 3};
    mesh_t mesh = {.index_count = 3};
    if (!test_check(meshlet_create(&mesh.meshlets, &cpu, 2) == MESH_OK, "large mesh extent"))
        return;
    /* The nearest x - y lies one source float step beyond the right clip plane. */
    mat4_t clip = mat_scale(vec_make(1, 1 / (2 * origin), 1));
    clip.m[MAT_ORDER] = -1;
    meshlet_runs_t runs = meshlet_select(mesh, clip);
    test_check(runs.count == 1, "keep a box inside the rounding margin at large coordinates");
    runs = meshlet_select(mesh, mat_replace_translation(clip, vec_make(1, 0, 0)));
    test_check(runs.count == 0, "cull the same box well beyond the rounding margin");
    meshlet_destroy(mesh.meshlets);
}

static void test_meshlet_budget(void)
{
    enum { PARTS = MESHLET_MAX_DRAWS * 2 + 3, INDICES = PARTS * MESHLET_INDICES };
    mesh_vertex_t vertices[] = {{.px = 0}, {.px = 4}};
    uint32_t indices[INDICES] = {0};
    for (size_t i = 0; i < INDICES; i++) {
        size_t part = i / MESHLET_INDICES;
        indices[i] = (uint32_t)(part % 2 || part == MESHLET_MAX_DRAWS * 2);
    }
    mesh_cpu_t cpu = {.vertices = vertices, .vertex_count = 2,
                      .indices = indices, .index_count = INDICES};
    mesh_t mesh = {.index_count = INDICES};
    mesh_status_t status = meshlet_create(&mesh.meshlets, &cpu, MESHLET_MAX_DRAWS);
    if (!test_check(status == MESH_OK, "fragmented meshlets"))
        return;
    meshlet_runs_t runs = meshlet_select(mesh, mat_identity());
    test_check(runs.count == MESHLET_MAX_DRAWS, "cap disjoint draws without losing visibility");
    size_t first = 0;
    for (size_t i = 0; i < runs.count; i++) {
        meshlet_range_t range = runs.ranges[i];
        test_check(range.first >= first && range.end > range.first && range.end <= INDICES,
                   "meshlet draws preserve source order");
        first = range.end;
    }
    for (size_t i = 0; i < PARTS; i++) {
        size_t retained = 0;
        for (size_t j = 0; j < runs.count; j++) {
            meshlet_range_t range = runs.ranges[j];
            if (range.first <= i * MESHLET_INDICES && range.end >= (i + 1) * MESHLET_INDICES)
                retained++;
        }
        if (indices[i * MESHLET_INDICES] == 0)
            test_check(retained == 1, "each visible interval appears exactly once");
    }
    meshlet_destroy(mesh.meshlets);
}

static void test_meshlet_errors(void)
{
    mesh_vertex_t vertex = {0};
    uint32_t indices[MESHLET_INDICES + MESH_TRIANGLE_CORNERS] = {0};
    size_t count = sizeof(indices) / sizeof(indices[0]);
    mesh_cpu_t cpu = {.vertices = &vertex, .vertex_count = 1,
                      .indices = indices, .index_count = count};
    meshlet_set_t *set = NULL;
    test_check(meshlet_create(&set, &cpu, 0) == MESH_ERR_ARG && !set, "reject a zero budget");
    test_check(meshlet_create(&set, &cpu, MESHLET_MAX_DRAWS + 1) == MESH_ERR_ARG && !set,
               "reject an unsupported draw budget");
    indices[count - 1] = 1;
    test_check(meshlet_create(&set, &cpu, 1) == MESH_ERR_ARG && !set, "reject bad final index");
    indices[count - 1] = 0;
    vertex.pz = NAN;
    test_check(meshlet_create(&set, &cpu, 1) == MESH_ERR_ARG && !set, "reject nonfinite corners");
    vertex.pz = 0;
    cpu.index_count--;
    test_check(meshlet_create(&set, &cpu, 1) == MESH_ERR_ARG && !set, "reject partial triangles");
    cpu.index_count = SIZE_MAX;
    test_check(meshlet_create(&set, &cpu, 1) == MESH_ERR_LIMIT && !set, "reject buffer overflow");
}
