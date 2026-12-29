#ifndef NN_RELOAD_H
#define NN_RELOAD_H

#include "nn3d/render.h"

typedef enum {
    RELOAD_OK = 0,
    RELOAD_ERR_ARG = -1,
    RELOAD_ERR_MATERIAL = -2,
    RELOAD_ERR_MESH = -3,
    RELOAD_ERR_SHADER = -4,
    RELOAD_ERR_GL = -5
} reload_status_t;

/* Borrowed paths to local, trusted developer files. */
typedef struct {
    const char *material;
    const char *obj;
    const char *fragment;
} reload_paths_t;

/* Zero before first use. Owns the mesh and program. Never copy a live owner. */
typedef struct {
    scene_material_t material;
    mesh_t mesh;
    render_post_t post;
} reload_t;

/* Parse a terminated string of nine whitespace-separated values for linear tint RGB,
 * emission RGB, emission gain, metallic and roughness. Errors leave out unchanged.
 * No file IO or graphics context required. */
reload_status_t reload_material(scene_material_t *out, const char *text);

/* Synchronously replace the bundle between draws with its GL context current.
 * The post effect must sample u_scene, output f_color and may use u_time and
 * u_resolution as in render_post_init. Material and GLSL files are limited to
 * 255 and 8191 bytes respectively. Reject invalid edits without replacing any handle.
 * After success, refresh all borrowed copies and advance affected planar revisions.
 * This developer tool consumes and reports a pending GL error as RELOAD_ERR_GL. */
reload_status_t reload_files(reload_t *live, reload_paths_t paths);

/* Release with the owning context current. Safe on NULL and zeroed storage. */
void reload_deinit(reload_t *live);

#endif /* NN_RELOAD_H */
