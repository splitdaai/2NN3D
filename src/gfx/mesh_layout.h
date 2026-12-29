#ifndef NN_GFX_MESH_LAYOUT_H
#define NN_GFX_MESH_LAYOUT_H

#include "nn3d/mesh_gpu.h"

/* Each section contains six floats per vertex. */
enum { MESH_SECTION_BYTES = offsetof(mesh_vertex_t, u) };
_Static_assert(sizeof(mesh_vertex_t) == 2 * MESH_SECTION_BYTES, "two mesh streams");

/* Validated counts with NULL data reserve storage for incremental uploads. */
mesh_status_t mesh_create_buffers(mesh_t *out_mesh, const mesh_cpu_t *cpu);

/* Describes mesh_vertex_t on the bound VAO from the current array buffer. */
void mesh_bind_attribs(uint32_t split_vertices);

/* Describes anim_weights_t on the bound VAO from the current array buffer. */
void mesh_bind_influences(void);

#endif /* NN_GFX_MESH_LAYOUT_H */
