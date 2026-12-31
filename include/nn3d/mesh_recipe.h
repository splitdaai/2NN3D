#ifndef NN_MESH_RECIPE_H
#define NN_MESH_RECIPE_H

#include "nn3d/mesh.h"

/* Optional function supplied by the game for both loading and offline compilation.
 * Borrow a source mesh and the requested batch path relative to the asset directory.
 * Fill a zeroed output with an owned static mesh or return a mesh error. All pointers
 * are required. Release the output with mesh_cpu_deinit. */
mesh_status_t game_build_mesh(mesh_cpu_t *out, const mesh_cpu_t *source, const char *name);

#endif
