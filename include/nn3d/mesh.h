#ifndef NN_MESH_H
#define NN_MESH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    MESH_OK = 0,
    MESH_ERR_ARG = -1,
    MESH_ERR_FILE = -2,
    MESH_ERR_ALLOC = -3,
    MESH_ERR_LIMIT = -4,
    MESH_ERR_PARSE = -5,
    MESH_ERR_GL = -6
} mesh_status_t;

/* Non-owning GPU handle. This header only names it, so headless code can
 * carry one. mesh_gpu.h creates, draws, and destroys the buffers. */
typedef struct {
    uint32_t vao;
    uint32_t vbo;
    uint32_t ebo;
    int32_t index_count;
    float radius_m; /* Local bounding sphere centred on the mesh origin. */
} mesh_t;

typedef struct {
    float px;
    float py;
    float pz;
    float nx;
    float ny;
    float nz;
    float u;
    float v;
} mesh_vertex_t;

/* Unit tangent and sign. Reconstruct the bitangent as w * cross(unit normal, xyz). */
typedef struct {
    float x;
    float y;
    float z;
    float w;
} mesh_tangent_t;

/* CPU mesh. vertices and indices are owned. */
typedef struct {
    mesh_vertex_t *vertices;
    uint32_t *indices;
    size_t vertex_count;
    size_t index_count;
} mesh_cpu_t;

/* Local origin-centred radius of all CPU vertices. Returns zero for missing or empty storage. */
float mesh_radius(const mesh_cpu_t *cpu);

/* Clears a GPU handle. Does not touch the device. */
mesh_t mesh_empty(void);

/* True when the handle names a vertex array. */
bool mesh_is_live(mesh_t mesh);

/* Parses a triangle/quad OBJ file into owned CPU arrays. Positive indices support
 * v, v/vt, v//vn and v/vt/vn. Missing UVs default to (0,0). Missing normals
 * use the triangle winding. A degenerate face cannot supply a missing normal.
 * Fails with MESH_ERR_ARG on a NULL argument, MESH_ERR_FILE when the file
 * cannot be opened or read, MESH_ERR_ALLOC on allocation failure, MESH_ERR_LIMIT
 * when a line, the line count, or a table cap is exceeded, MESH_ERR_PARSE
 * on a bad record, a face with more than four corners, or no face. */
mesh_status_t mesh_cpu_parse_obj(mesh_cpu_t *out_cpu, const char *path);

/* Parses the same OBJ records from exactly size bytes, with no trailing terminator required.
 * Embedded NUL is a parse error. NULL bytes are valid only with size zero (no face).
 * Supply empty output storage. On parse, limit or allocation failure it remains empty. */
mesh_status_t mesh_cpu_parse_obj_buffer(mesh_cpu_t *out_cpu, const uint8_t *bytes, size_t size);

/* Writes one tangent per vertex of an indexed triangle mesh. Supply a separate
 * output array with capacity in elements. Split vertices at mirrored UV seams.
 * Missing or degenerate UVs get a stable perpendicular when no face contributes.
 * MESH_ERR_ARG rejects NULL storage, empty or incomplete triangles, invalid indices,
 * nonfinite attributes and zero normals. MESH_ERR_LIMIT reports insufficient capacity
 * or unrepresentable array sizes. MESH_ERR_ALLOC reports scratch allocation failure.
 * The mesh is borrowed and output stays unchanged on error. */
mesh_status_t mesh_cpu_tangents(const mesh_cpu_t *cpu, mesh_tangent_t *out, size_t capacity);

/* Releases CPU arrays. Safe on a zeroed mesh. */
void mesh_cpu_deinit(mesh_cpu_t *cpu);

#endif /* NN_MESH_H */
