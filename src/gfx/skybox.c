/* skybox.c: owns the unit-cube mesh and the cubemap texture. */

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "gl.h"
#include "nn3d/mesh_gpu.h"
#include "nn3d/skybox.h"

enum {
    SKY_X0_Y0_Z0 = 0,
    SKY_X1_Y0_Z0 = 1,
    SKY_X1_Y1_Z0 = 2,
    SKY_X0_Y1_Z0 = 3,
    SKY_X0_Y0_Z1 = 4,
    SKY_X1_Y0_Z1 = 5,
    SKY_X1_Y1_Z1 = 6,
    SKY_X0_Y1_Z1 = 7,
    SKY_CORNERS = 8,
    SKY_INDEX_COUNT = 36
};

/* Unit-cube corner positions, indexed by the SKY_X_Y_Z names above. */
static const mesh_vertex_t SKY_VERTICES[SKY_CORNERS] = {
    [SKY_X0_Y0_Z0] = { .px = -1.0f, .py = -1.0f, .pz = -1.0f },
    [SKY_X1_Y0_Z0] = { .px = 1.0f, .py = -1.0f, .pz = -1.0f },
    [SKY_X1_Y1_Z0] = { .px = 1.0f, .py = 1.0f, .pz = -1.0f },
    [SKY_X0_Y1_Z0] = { .px = -1.0f, .py = 1.0f, .pz = -1.0f },
    [SKY_X0_Y0_Z1] = { .px = -1.0f, .py = -1.0f, .pz = 1.0f },
    [SKY_X1_Y0_Z1] = { .px = 1.0f, .py = -1.0f, .pz = 1.0f },
    [SKY_X1_Y1_Z1] = { .px = 1.0f, .py = 1.0f, .pz = 1.0f },
    [SKY_X0_Y1_Z1] = { .px = -1.0f, .py = 1.0f, .pz = 1.0f }
};

static const uint32_t SKY_INDICES[SKY_INDEX_COUNT] = {
    SKY_X0_Y0_Z1, SKY_X1_Y0_Z1, SKY_X1_Y1_Z1,
    SKY_X0_Y0_Z1, SKY_X1_Y1_Z1, SKY_X0_Y1_Z1,
    SKY_X1_Y0_Z0, SKY_X0_Y0_Z0, SKY_X0_Y1_Z0,
    SKY_X1_Y0_Z0, SKY_X0_Y1_Z0, SKY_X1_Y1_Z0,
    SKY_X0_Y0_Z0, SKY_X0_Y0_Z1, SKY_X0_Y1_Z1,
    SKY_X0_Y0_Z0, SKY_X0_Y1_Z1, SKY_X0_Y1_Z0,
    SKY_X1_Y0_Z1, SKY_X1_Y0_Z0, SKY_X1_Y1_Z0,
    SKY_X1_Y0_Z1, SKY_X1_Y1_Z0, SKY_X1_Y1_Z1,
    SKY_X0_Y1_Z1, SKY_X1_Y1_Z1, SKY_X1_Y1_Z0,
    SKY_X0_Y1_Z1, SKY_X1_Y1_Z0, SKY_X0_Y1_Z0,
    SKY_X0_Y0_Z0, SKY_X1_Y0_Z0, SKY_X1_Y0_Z1,
    SKY_X0_Y0_Z0, SKY_X1_Y0_Z1, SKY_X0_Y0_Z1
};

/* Fills an owned CPU cube. The caller destroys it. */
static mesh_status_t sky_build_cpu(mesh_cpu_t *out_cpu);

/* Maps a mesh failure onto a skybox status. */
static skybox_status_t sky_from_mesh(mesh_status_t status);

/* Maps a texture failure onto a skybox status. */
static skybox_status_t sky_from_texture(texture_status_t status);

skybox_t skybox_empty(void)
{
    return (skybox_t){ .mesh = mesh_empty(), .texture = texture_empty() };
}

skybox_status_t skybox_load(skybox_t *out, const char *const *paths)
{
    if (out == NULL || paths == NULL)
        return SKYBOX_ERR_ARG;
    *out = skybox_empty();
    mesh_cpu_t cpu = {0};
    mesh_status_t mesh_status = sky_build_cpu(&cpu);
    if (mesh_status != MESH_OK) {
        mesh_cpu_deinit(&cpu);
        return sky_from_mesh(mesh_status);
    }
    mesh_status = mesh_upload(&out->mesh, &cpu);
    mesh_cpu_deinit(&cpu);
    if (mesh_status != MESH_OK)
        return sky_from_mesh(mesh_status);
    texture_status_t texture_status = texture_load_cube(&out->texture, paths, TEXTURE_SRGB);
    if (texture_status != TEXTURE_OK) {
        skybox_deinit(out);
        return sky_from_texture(texture_status);
    }
    assert(mesh_is_live(out->mesh));
    assert(texture_is_live(out->texture));
    return SKYBOX_OK;
}

void skybox_draw(const skybox_t *sky)
{
    assert(sky != NULL);
    assert(mesh_is_live(sky->mesh));
    assert(texture_is_live(sky->texture));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_CUBE_MAP, (GLuint)sky->texture.id);
    mesh_draw(sky->mesh);
}

void skybox_deinit(skybox_t *sky)
{
    if (sky == NULL)
        return;
    mesh_deinit(&sky->mesh);
    texture_deinit(&sky->response);
    texture_deinit(&sky->radiance);
    texture_deinit(&sky->texture);
}

static mesh_status_t sky_build_cpu(mesh_cpu_t *out_cpu)
{
    assert(out_cpu != NULL);
    out_cpu->vertices = calloc((size_t)SKY_CORNERS, sizeof(mesh_vertex_t));
    out_cpu->indices = calloc((size_t)SKY_INDEX_COUNT, sizeof(uint32_t));
    if (out_cpu->vertices == NULL || out_cpu->indices == NULL)
        return MESH_ERR_ALLOC;
    out_cpu->vertex_count = (size_t)SKY_CORNERS;
    out_cpu->index_count = (size_t)SKY_INDEX_COUNT;
    memcpy(out_cpu->vertices, SKY_VERTICES, sizeof(SKY_VERTICES));
    memcpy(out_cpu->indices, SKY_INDICES, sizeof(SKY_INDICES));
    /* Direction-only sky vertices have no 2D surface or tangent attribute in the shader. */
    return MESH_OK;
}

static skybox_status_t sky_from_mesh(mesh_status_t status)
{
    if (status == MESH_ERR_ALLOC)
        return SKYBOX_ERR_ALLOC;
    if (status != MESH_OK)
        return SKYBOX_ERR_MESH;
    return SKYBOX_OK;
}

static skybox_status_t sky_from_texture(texture_status_t status)
{
    if (status != TEXTURE_OK)
        return SKYBOX_ERR_TEXTURE;
    return SKYBOX_OK;
}
