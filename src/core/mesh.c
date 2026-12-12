/* mesh.c: owns OBJ parsing into CPU vertex and index arrays. */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/mesh.h"
#include "nn3d/vec.h"

enum {
    MESH_MAX_POSITIONS = 8192,
    MESH_MAX_UVS = 8192,
    MESH_MAX_NORMALS = 8192,
    MESH_MAX_VERTICES = 8192,
    MESH_MAX_INDICES = 32768,
    MESH_MAX_LINES = 20000,
    MESH_LINE_BYTES = 256,
    /* fgets formerly reserved one byte each for the newline and terminator. */
    MESH_LINE_TEXT_MAX = MESH_LINE_BYTES - 2,
    MESH_FILE_MAX_BYTES = MESH_MAX_LINES * (MESH_LINE_TEXT_MAX + 1),
    MESH_READ_BLOCK = 4096,
    MESH_GROWTH_FACTOR = 2,
    MESH_DECIMAL_BASE = 10,
    MESH_QUAD_CORNERS = 4,
    MESH_TRIANGLE_CORNERS = 3,
    MESH_UV_FLOATS = 2
};

typedef struct {
    int32_t position;
    int32_t uv;
    int32_t normal;
} mesh_key_t;

/* Position selects a chain of UV/normal variants. Links are one-based vertex
 * indices so a zero-initialized table has no chains. */
typedef struct {
    uint16_t uv;
    uint16_t normal;
    uint16_t next;
} mesh_variant_t;

typedef struct {
    uint16_t first[MESH_MAX_POSITIONS];
    mesh_variant_t variants[MESH_MAX_VERTICES];
} mesh_lookup_t;

_Static_assert(MESH_MAX_UVS <= UINT16_MAX && MESH_MAX_NORMALS <= UINT16_MAX &&
               MESH_MAX_VERTICES <= UINT16_MAX, "OBJ lookup fields must fit");

typedef struct {
    vec3_t *positions;
    vec3_t *normals;
    float *uvs;
    mesh_lookup_t *lookup;
    mesh_vertex_t *vertices;
    uint32_t *indices;
    size_t position_count;
    size_t normal_count;
    size_t uv_count;
    size_t vertex_count;
    size_t index_count;
} mesh_parse_t;

/* Propagates any non-OK status. Permitted only in functions that acquire nothing. */
#define MESH_TRY(expr)                      \
    do {                                    \
        mesh_status_t mesh_try_s_ = (expr); \
        if (mesh_try_s_ != MESH_OK)         \
            return mesh_try_s_;             \
    } while (0)

/* Allocates the bounded parse tables. Fails with MESH_ERR_ALLOC. */
static mesh_status_t mesh_parse_init(mesh_parse_t *parse);

/* Releases parse tables. Safe on a zeroed parse. */
static void mesh_parse_deinit(mesh_parse_t *parse);

/* Reads a bounded stream into owned bytes, then calls the public memory parser. */
static mesh_status_t mesh_read_obj(mesh_cpu_t *out_cpu, FILE *file);

/* Parses whole length-delimited lines. Enforces the same line limits with or without a newline. */
static mesh_status_t mesh_parse_bytes(mesh_parse_t *parse, const uint8_t *bytes, size_t size);

/* Consumes one whole record from the bounded input. The output count includes any newline. */
static mesh_status_t mesh_parse_record(mesh_parse_t *parse, size_t *out_consumed,
                                       const uint8_t *bytes, size_t size);

/* Parses one line. Unknown record types are skipped. */
static mesh_status_t mesh_parse_line(mesh_parse_t *parse, const char *line);

/* True when line begins with prefix. */
static bool mesh_starts(const char *line, const char *prefix);

/* Appends one "vt u v" record. */
static mesh_status_t mesh_parse_uv(mesh_parse_t *parse, const char *line);

/* Appends one "vn x y z" record. */
static mesh_status_t mesh_parse_normal(mesh_parse_t *parse, const char *line);

/* Appends one "v x y z" record. */
static mesh_status_t mesh_parse_position(mesh_parse_t *parse, const char *line);

/* Appends a triangle or a quad from the corners after "f ".
 * Fails with MESH_ERR_PARSE on fewer than three or more than four corners. */
static mesh_status_t mesh_parse_face(mesh_parse_t *parse, const char *line);

/* Next whitespace-delimited token. False at end of line. */
static bool mesh_next_token(const char **cursor, char *token, size_t token_len);

/* Parses a positive decimal index, advancing the cursor to its delimiter. */
static mesh_status_t mesh_read_index(int32_t *out, const char **cursor, int32_t maximum);

/* Rejects a missing or out-of-range position before any vertex table access. */
static bool mesh_is_position_valid(const mesh_parse_t *parse, int32_t position);

/* Resolves a triangle's flat normal only if at least one corner needs it. */
static mesh_status_t mesh_face_normal(const mesh_parse_t *parse, vec3_t *out,
                                      const mesh_key_t *keys);

/* Parses the four OBJ corner forms. Zero marks an omitted attribute. */
static mesh_status_t mesh_parse_corner(const char *token, mesh_key_t *out_key);

/* Appends one triangle, deduplicating corners. */
static mesh_status_t mesh_emit_triangle(mesh_parse_t *parse, const mesh_key_t *keys);

/* Finds or appends one corner. Writes the vertex index. */
static mesh_status_t mesh_emit_corner(mesh_parse_t *parse, uint32_t *out_index, mesh_key_t key,
                                      vec3_t flat);

/* Only corners with explicit normals can share a vertex across triangles. */
static bool mesh_is_shareable(mesh_key_t key);

/* Writes the first matching vertex index on a hit. Leaves out_index unchanged on a miss. */
static bool mesh_find_variant(const mesh_parse_t *parse, uint32_t *out_index, mesh_key_t key);

/* Prepends the new vertex at vertex_count to its position's one-based chain. */
static void mesh_link_variant(mesh_parse_t *parse, mesh_key_t key);

/* Fills one vertex from the parse tables. The key was range-checked. */
static mesh_vertex_t mesh_make_vertex(const mesh_parse_t *parse, mesh_key_t key, vec3_t flat);

/* Copies the used vertices into an owned CPU mesh. */
static mesh_status_t mesh_parse_publish(const mesh_parse_t *parse, mesh_cpu_t *out_cpu);

float mesh_radius(const mesh_cpu_t *cpu)
{
    if (cpu == NULL || cpu->vertices == NULL)
        return 0;
    float squared = 0.0f;
    for (size_t idx = 0; idx < cpu->vertex_count; idx++) {
        const mesh_vertex_t *v = &cpu->vertices[idx];
        squared = fmaxf(squared, v->px * v->px + v->py * v->py + v->pz * v->pz);
    }
    return sqrtf(squared);
}

mesh_t mesh_empty(void)
{
    return (mesh_t){ .vao = 0, .vbo = 0, .ebo = 0, .index_count = 0 };
}

bool mesh_is_live(mesh_t mesh)
{
    return mesh.vao != 0;
}

mesh_status_t mesh_cpu_parse_obj(mesh_cpu_t *out_cpu, const char *path)
{
    if (out_cpu == NULL || path == NULL)
        return MESH_ERR_ARG;
    *out_cpu = (mesh_cpu_t){0};
    FILE *file = fopen(path, "rb");
    if (file == NULL)
        return MESH_ERR_FILE;
    mesh_status_t status = mesh_read_obj(out_cpu, file);
    if (fclose(file) != 0 && status == MESH_OK) {
        mesh_cpu_deinit(out_cpu);
        return MESH_ERR_FILE;
    }
    return status;
}

mesh_status_t mesh_cpu_parse_obj_buffer(mesh_cpu_t *out_cpu, const uint8_t *bytes, size_t size)
{
    if (out_cpu == NULL || (bytes == NULL && size != 0))
        return MESH_ERR_ARG;
    *out_cpu = (mesh_cpu_t){0};
    if (size == 0)
        return MESH_ERR_PARSE;
    if (size > MESH_FILE_MAX_BYTES)
        return MESH_ERR_LIMIT;
    mesh_parse_t parse = {0};
    mesh_status_t status = mesh_parse_init(&parse);
    if (status != MESH_OK)
        return status;
    status = mesh_parse_bytes(&parse, bytes, size);
    if (status == MESH_OK)
        status = mesh_parse_publish(&parse, out_cpu);
    mesh_parse_deinit(&parse);
    return status;
}

void mesh_cpu_deinit(mesh_cpu_t *cpu)
{
    if (cpu == NULL)
        return;
    free(cpu->vertices);
    free(cpu->indices);
    cpu->vertices = NULL;
    cpu->indices = NULL;
    cpu->vertex_count = 0;
    cpu->index_count = 0;
}

static mesh_status_t mesh_parse_init(mesh_parse_t *parse)
{
    memset(parse, 0, sizeof(*parse));
    parse->positions = calloc((size_t)MESH_MAX_POSITIONS, sizeof(vec3_t));
    parse->normals = calloc((size_t)MESH_MAX_NORMALS, sizeof(vec3_t));
    parse->uvs = calloc((size_t)MESH_MAX_UVS * (size_t)MESH_UV_FLOATS, sizeof(float));
    parse->lookup = calloc(1, sizeof(*parse->lookup));
    parse->vertices = calloc((size_t)MESH_MAX_VERTICES, sizeof(mesh_vertex_t));
    parse->indices = calloc((size_t)MESH_MAX_INDICES, sizeof(uint32_t));
    if (parse->positions == NULL || parse->normals == NULL || parse->uvs == NULL
        || parse->lookup == NULL || parse->vertices == NULL || parse->indices == NULL) {
        mesh_parse_deinit(parse);
        return MESH_ERR_ALLOC;
    }
    return MESH_OK;
}

static void mesh_parse_deinit(mesh_parse_t *parse)
{
    if (parse == NULL)
        return;
    free(parse->positions);
    free(parse->normals);
    free(parse->uvs);
    free(parse->lookup);
    free(parse->vertices);
    free(parse->indices);
    memset(parse, 0, sizeof(*parse));
}

static mesh_status_t mesh_read_obj(mesh_cpu_t *out_cpu, FILE *file)
{
    assert(out_cpu != NULL && file != NULL);
    size_t size = 0;
    uint8_t *bytes = NULL;
    mesh_status_t status = MESH_ERR_LIMIT;
    /* One extra byte distinguishes an exactly full stream from an oversized one. */
    while (size < MESH_FILE_MAX_BYTES + 1) {
        size_t capacity = size == 0 ? MESH_READ_BLOCK : size * MESH_GROWTH_FACTOR;
        if (capacity > MESH_FILE_MAX_BYTES + 1)
            capacity = MESH_FILE_MAX_BYTES + 1;
        uint8_t *grown = realloc(bytes, capacity);
        if (grown == NULL) {
            status = MESH_ERR_ALLOC;
            break;
        }
        bytes = grown;
        size += fread(bytes + size, 1, capacity - size, file);
        if (ferror(file)) {
            status = MESH_ERR_FILE;
            break;
        }
        if (size < capacity) {
            status = mesh_cpu_parse_obj_buffer(out_cpu, bytes, size);
            break;
        }
    }
    free(bytes);
    return status;
}

static mesh_status_t mesh_parse_bytes(mesh_parse_t *parse, const uint8_t *bytes, size_t size)
{
    assert(parse != NULL && bytes != NULL && size <= MESH_FILE_MAX_BYTES);
    for (size_t lines = 0; lines < MESH_MAX_LINES && size > 0; lines++) {
        size_t consumed = 0;
        MESH_TRY(mesh_parse_record(parse, &consumed, bytes, size));
        bytes += consumed;
        size -= consumed;
    }
    if (size != 0)
        return MESH_ERR_LIMIT;
    if (parse->index_count == 0)
        return MESH_ERR_PARSE;
    return MESH_OK;
}

static mesh_status_t mesh_parse_record(mesh_parse_t *parse, size_t *out_consumed,
                                       const uint8_t *bytes, size_t size)
{
    assert(parse != NULL && out_consumed != NULL && bytes != NULL && size != 0);
    size_t window = size < MESH_LINE_BYTES ? size : MESH_LINE_BYTES;
    const uint8_t *newline = memchr(bytes, '\n', window);
    size_t length = newline == NULL ? window : (size_t)(newline - bytes);
    if (length > MESH_LINE_TEXT_MAX)
        return MESH_ERR_LIMIT;
    if (memchr(bytes, 0, length) != NULL)
        return MESH_ERR_PARSE;
    char line[MESH_LINE_BYTES];
    memcpy(line, bytes, length);
    line[length] = '\0';
    MESH_TRY(mesh_parse_line(parse, line));
    *out_consumed = length + (newline != NULL ? 1u : 0u);
    return MESH_OK;
}

static mesh_status_t mesh_parse_line(mesh_parse_t *parse, const char *line)
{
    if (line[0] == '\0' || line[0] == '#' || line[0] == '\n')
        return MESH_OK;
    if (mesh_starts(line, "vt "))
        return mesh_parse_uv(parse, line);
    if (mesh_starts(line, "vn "))
        return mesh_parse_normal(parse, line);
    if (mesh_starts(line, "v "))
        return mesh_parse_position(parse, line);
    if (mesh_starts(line, "f "))
        return mesh_parse_face(parse, line + 2);
    return MESH_OK;
}

static bool mesh_starts(const char *line, const char *prefix)
{
    size_t len = strlen(prefix);

    return strncmp(line, prefix, len) == 0;
}

static mesh_status_t mesh_parse_uv(mesh_parse_t *parse, const char *line)
{
    float u = 0.0f;
    float v = 0.0f;

    if (parse->uv_count >= (size_t)MESH_MAX_UVS)
        return MESH_ERR_LIMIT;
    if (sscanf(line, "vt %f %f", &u, &v) != 2)
        return MESH_ERR_PARSE;
    parse->uvs[parse->uv_count * (size_t)MESH_UV_FLOATS] = u;
    parse->uvs[parse->uv_count * (size_t)MESH_UV_FLOATS + 1] = v;
    parse->uv_count += 1;
    return MESH_OK;
}

static mesh_status_t mesh_parse_normal(mesh_parse_t *parse, const char *line)
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    if (parse->normal_count >= (size_t)MESH_MAX_NORMALS)
        return MESH_ERR_LIMIT;
    if (sscanf(line, "vn %f %f %f", &x, &y, &z) != 3)
        return MESH_ERR_PARSE;
    parse->normals[parse->normal_count] = vec_make(x, y, z);
    parse->normal_count += 1;
    return MESH_OK;
}

static mesh_status_t mesh_parse_position(mesh_parse_t *parse, const char *line)
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    if (parse->position_count >= (size_t)MESH_MAX_POSITIONS)
        return MESH_ERR_LIMIT;
    if (sscanf(line, "v %f %f %f", &x, &y, &z) != 3)
        return MESH_ERR_PARSE;
    parse->positions[parse->position_count] = vec_make(x, y, z);
    parse->position_count += 1;
    return MESH_OK;
}

static mesh_status_t mesh_parse_face(mesh_parse_t *parse, const char *line)
{
    const char *cursor = line;
    mesh_key_t keys[MESH_QUAD_CORNERS];
    size_t count = 0;
    char token[MESH_LINE_BYTES];

    while (mesh_next_token(&cursor, token, sizeof(token))) {
        if (count >= (size_t)MESH_QUAD_CORNERS)
            return MESH_ERR_PARSE;
        MESH_TRY(mesh_parse_corner(token, &keys[count]));
        count += 1;
    }
    if (count < (size_t)MESH_TRIANGLE_CORNERS)
        return MESH_ERR_PARSE;
    MESH_TRY(mesh_emit_triangle(parse, keys));
    if (count < (size_t)MESH_QUAD_CORNERS)
        return MESH_OK;

    const mesh_key_t second[MESH_TRIANGLE_CORNERS] = { keys[0], keys[2], keys[3] };
    return mesh_emit_triangle(parse, second);
}

static bool mesh_next_token(const char **cursor, char *token, size_t token_len)
{
    const char *src = *cursor;
    size_t count = 0;

    assert(cursor != NULL);
    assert(token != NULL);
    assert(token_len > 1);
    while (*src == ' ' || *src == '\t')
        src++;
    if (*src == '\0' || *src == '\n' || *src == '\r' || *src == '#') {
        *cursor = src;
        return false;
    }
    while (*src != '\0' && *src != ' ' && *src != '\t' && *src != '\n' && *src != '\r') {
        if (count + 1 >= token_len)
            return false;
        token[count] = *src;
        count += 1;
        src += 1;
    }
    token[count] = '\0';
    *cursor = src;
    return true;
}

static mesh_status_t mesh_parse_corner(const char *token, mesh_key_t *out_key)
{
    const char *cursor = token;
    *out_key = (mesh_key_t){0};
    MESH_TRY(mesh_read_index(&out_key->position, &cursor, MESH_MAX_POSITIONS));
    if (*cursor == '\0')
        return MESH_OK;
    if (*cursor++ != '/')
        return MESH_ERR_PARSE;
    if (*cursor != '/') {
        MESH_TRY(mesh_read_index(&out_key->uv, &cursor, MESH_MAX_UVS));
        if (*cursor == '\0')
            return MESH_OK;
    }
    if (*cursor++ != '/')
        return MESH_ERR_PARSE;
    MESH_TRY(mesh_read_index(&out_key->normal, &cursor, MESH_MAX_NORMALS));
    return *cursor == '\0' ? MESH_OK : MESH_ERR_PARSE;
}

static mesh_status_t mesh_read_index(int32_t *out, const char **cursor, int32_t maximum)
{
    assert(out != NULL && cursor != NULL);
    const char *start = *cursor;
    if (*start < '0' || *start > '9')
        return MESH_ERR_PARSE;
    char *end = NULL;
    long value = strtol(start, &end, MESH_DECIMAL_BASE);
    if (value <= 0 || value > maximum)
        return MESH_ERR_PARSE;
    *out = (int32_t)value;
    *cursor = end;
    return MESH_OK;
}

static bool mesh_is_position_valid(const mesh_parse_t *parse, int32_t position)
{
    assert(parse != NULL);
    return position > 0 && (size_t)position <= parse->position_count;
}

static mesh_status_t mesh_face_normal(const mesh_parse_t *parse, vec3_t *out,
                                      const mesh_key_t *keys)
{
    assert(out != NULL && keys != NULL);
    vec3_t points[MESH_TRIANGLE_CORNERS];
    bool needed = false;
    for (size_t idx = 0; idx < MESH_TRIANGLE_CORNERS; idx++) {
        assert(mesh_is_position_valid(parse, keys[idx].position));
        points[idx] = parse->positions[keys[idx].position - 1];
        needed = needed || keys[idx].normal == 0;
    }
    if (!needed)
        return MESH_OK;
    *out = vec_normalize(vec_cross(vec_sub(points[1], points[0]), vec_sub(points[2], points[0])));
    return vec_length(*out) > 0 ? MESH_OK : MESH_ERR_PARSE;
}

static mesh_status_t mesh_emit_triangle(mesh_parse_t *parse, const mesh_key_t *keys)
{
    if (parse->index_count + (size_t)MESH_TRIANGLE_CORNERS > (size_t)MESH_MAX_INDICES)
        return MESH_ERR_LIMIT;
    for (size_t i = 0; i < MESH_TRIANGLE_CORNERS; i++) {
        if (!mesh_is_position_valid(parse, keys[i].position))
            return MESH_ERR_PARSE;
    }
    vec3_t flat = vec_zero();
    MESH_TRY(mesh_face_normal(parse, &flat, keys));
    /* Negative keys keep generated normals distinct across triangle boundaries. */
    int32_t face_key = -(int32_t)(parse->index_count + 1);
    for (size_t corner = 0; corner < MESH_TRIANGLE_CORNERS; corner++) {
        mesh_key_t key = keys[corner];
        if (key.normal == 0)
            key.normal = face_key;
        uint32_t index = 0;
        MESH_TRY(mesh_emit_corner(parse, &index, key, flat));
        parse->indices[parse->index_count] = index;
        parse->index_count += 1;
    }
    return MESH_OK;
}

static mesh_status_t mesh_emit_corner(mesh_parse_t *parse, uint32_t *out_index, mesh_key_t key,
                                      vec3_t flat)
{
    assert(parse != NULL && out_index != NULL);
    assert(parse->vertex_count <= (size_t)MESH_MAX_VERTICES);
    bool shareable = mesh_is_shareable(key);
    if (!mesh_is_position_valid(parse, key.position) || (size_t)key.uv > parse->uv_count ||
        (shareable && (size_t)key.normal > parse->normal_count))
        return MESH_ERR_PARSE;
    if (shareable && mesh_find_variant(parse, out_index, key))
        return MESH_OK;
    if (parse->vertex_count >= (size_t)MESH_MAX_VERTICES)
        return MESH_ERR_LIMIT;
    parse->vertices[parse->vertex_count] = mesh_make_vertex(parse, key, flat);
    if (shareable)
        mesh_link_variant(parse, key);
    *out_index = (uint32_t)parse->vertex_count;
    parse->vertex_count += 1;
    return MESH_OK;
}

static bool mesh_is_shareable(mesh_key_t key)
{
    assert(key.normal != 0);
    return key.normal > 0;
}

static bool mesh_find_variant(const mesh_parse_t *parse, uint32_t *out_index, mesh_key_t key)
{
    assert(parse != NULL && parse->lookup != NULL && out_index != NULL);
    assert(mesh_is_position_valid(parse, key.position) && mesh_is_shareable(key));
    const mesh_lookup_t *lookup = parse->lookup;
    uint16_t link = lookup->first[(size_t)key.position - 1];
    for (size_t step = 0; step < parse->vertex_count && link != 0; step++) {
        assert((size_t)link <= parse->vertex_count);
        const mesh_variant_t *variant = &lookup->variants[link - 1];
        if (variant->uv == key.uv && variant->normal == key.normal) {
            *out_index = (uint32_t)link - 1;
            return true;
        }
        link = variant->next;
    }
    assert(link == 0);
    return false;
}

static void mesh_link_variant(mesh_parse_t *parse, mesh_key_t key)
{
    assert(parse != NULL && parse->lookup != NULL);
    assert(parse->vertex_count < (size_t)MESH_MAX_VERTICES);
    assert(mesh_is_position_valid(parse, key.position) && mesh_is_shareable(key));
    mesh_lookup_t *lookup = parse->lookup;
    uint16_t *first = &lookup->first[(size_t)key.position - 1];
    assert((size_t)*first <= parse->vertex_count);
    lookup->variants[parse->vertex_count] = (mesh_variant_t){
        .uv = (uint16_t)key.uv, .normal = (uint16_t)key.normal, .next = *first
    };
    *first = (uint16_t)(parse->vertex_count + 1);
}

static mesh_vertex_t mesh_make_vertex(const mesh_parse_t *parse, mesh_key_t key, vec3_t flat)
{
    assert(mesh_is_position_valid(parse, key.position));
    assert(key.normal < 0 || (size_t)key.normal <= parse->normal_count);
    assert((size_t)key.uv <= parse->uv_count);
    vec3_t position = parse->positions[(size_t)key.position - 1];
    vec3_t normal = key.normal > 0 ? parse->normals[key.normal - 1] : flat;

    mesh_vertex_t vertex = {
        .px = position.x, .py = position.y, .pz = position.z,
        .nx = normal.x, .ny = normal.y, .nz = normal.z
    };
    if (key.uv > 0) {
        size_t uv = ((size_t)key.uv - 1) * MESH_UV_FLOATS;
        vertex.u = parse->uvs[uv];
        vertex.v = parse->uvs[uv + 1];
    }
    return vertex;
}

static mesh_status_t mesh_parse_publish(const mesh_parse_t *parse, mesh_cpu_t *out_cpu)
{
    size_t vertex_bytes = parse->vertex_count * sizeof(mesh_vertex_t);
    size_t index_bytes = parse->index_count * sizeof(uint32_t);

    out_cpu->vertices = malloc(vertex_bytes);
    out_cpu->indices = malloc(index_bytes);
    if (out_cpu->vertices == NULL || out_cpu->indices == NULL) {
        mesh_cpu_deinit(out_cpu);
        return MESH_ERR_ALLOC;
    }
    memcpy(out_cpu->vertices, parse->vertices, vertex_bytes);
    memcpy(out_cpu->indices, parse->indices, index_bytes);
    out_cpu->vertex_count = parse->vertex_count;
    out_cpu->index_count = parse->index_count;
    return MESH_OK;
}
