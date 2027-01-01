#ifndef NN_MESH_H
#define NN_MESH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { MESH_TRIANGLE_CORNERS = 3, MESHLET_MAX_DRAWS = 8 };

typedef enum {
    MESH_OK = 0,
    MESH_ERR_ARG = -1,
    MESH_ERR_FILE = -2,
    MESH_ERR_ALLOC = -3,
    MESH_ERR_LIMIT = -4,
    MESH_ERR_PARSE = -5,
    MESH_ERR_GL = -6,
    MESH_ERR_WORKER = -7
} mesh_status_t;

/* Non-owning GPU handle. This header only names it, so headless code can
 * carry one. mesh_gpu.h creates, draws, and destroys the buffers. */
typedef struct {
    uint32_t vao;
    uint32_t vbo;
    uint32_t ebo;
    int32_t index_count;
    float radius_m; /* Local bounding sphere centred on the mesh origin. */
    uint32_t skin_vbo; /* Optional four-influence stream, separate from rigid vertices. */
    size_t joint_count;
    bool sequential; /* The element stream is exactly 0, 1, ... index_count-1. */
    bool part_tints; /* This scene VAO supplies a constant RGB per rigid part. */
    uint16_t vertex_revision; /* Advance on in-place edits and rebind every scene copy. */
    uint32_t split_vertices; /* Nonzero when UVs and tangents follow all positions and normals. */
    struct meshlet_set *meshlets; /* Optional bounds, shared with the GPU buffers. */
} mesh_t;

/* Unit tangent and sign. Bitangent = w * cross(unit normal, xyz). */
typedef struct {
    float x;
    float y;
    float z;
    float w;
} mesh_tangent_t;

typedef struct {
    float px;
    float py;
    float pz;
    float nx;
    float ny;
    float nz;
    float u;
    float v;
    mesh_tangent_t tangent;
} mesh_vertex_t;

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

/* Compute tangent frames in place after updating positions, normals or UVs.
 * Supply an indexed triangle list. Split vertices at mirrored UV seams. Singular
 * UVs use a stable perpendicular. Invalid data or zero normals give MESH_ERR_ARG.
 * Oversize arrays return MESH_ERR_LIMIT. Scratch failure returns MESH_ERR_ALLOC.
 * On failure all vertex data is unchanged. */
mesh_status_t mesh_cpu_tangents(mesh_cpu_t *cpu);

/* Releases CPU arrays. Safe on a zeroed mesh. */
void mesh_cpu_deinit(mesh_cpu_t *cpu);

#endif /* NN_MESH_H */
