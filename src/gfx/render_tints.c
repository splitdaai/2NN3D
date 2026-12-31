/* render_tints.c: retain fixed instance transforms while updating linear RGB separately. */

#include <assert.h>
#include <math.h>
#include <stdlib.h>

#include "gl.h"
#include "render_instances.h"

typedef struct {
    vec3_t position;
    float yaw_rad;
    float scale;
} tint_pose_t;

_Static_assert(offsetof(tint_pose_t, yaw_rad) == sizeof(vec3_t), "packed root");
_Static_assert(sizeof(vec3_t) == INSTANCE_RGB * sizeof(float), "packed RGB");
_Static_assert(sizeof(tint_pose_t) + sizeof(vec3_t) == sizeof(instance_t), "packed snapshot");

/* Check every component before publishing any of the caller's data. */
static bool tint_is_finite(vec3_t value);

/* Split an interleaved source into two tightly packed streams, rejecting invalid poses. */
static bool tint_pack(tint_pose_t *poses, vec3_t *colors, const instance_t *items, size_t count);

/* Create and populate one private array, releasing any partial result on failure. */
static render_status_t tint_upload(render_tints_t *tints, const tint_pose_t *poses,
                                    const vec3_t *colors, size_t count);

render_status_t render_tints_init(render_tints_t *tints, const instance_t *items, size_t count)
{
    if (!tints || tints->vao || tints->poses || tints->colors || !items || !count)
        return RENDER_ERR_ARG;
    if (count > INT32_MAX || count > (size_t)PTRDIFF_MAX / sizeof(instance_t))
        return RENDER_ERR_LIMIT;
    tint_pose_t *poses = malloc(count * sizeof(instance_t));
    if (!poses)
        return RENDER_ERR_LIMIT;
    vec3_t *colors = (void *)(poses + count);
    render_status_t status = RENDER_ERR_ARG;
    if (tint_pack(poses, colors, items, count))
        status = tint_upload(tints, poses, colors, count);
    free(poses);
    return status;
}

render_status_t render_tints_update(render_tints_t *tints, size_t first, const vec3_t *rgb,
                                    size_t count)
{
    if (!tints || !tints->vao || !tints->poses || !tints->colors || !rgb || !count ||
        first >= tints->count || count > tints->count - first)
        return RENDER_ERR_ARG;
    for (size_t i = 0; i < count; i++)
        if (!tint_is_finite(rgb[i]))
            return RENDER_ERR_ARG;
    GLsizeiptr bytes = (GLsizeiptr)(count * sizeof(*rgb));
    glBindBuffer(GL_ARRAY_BUFFER, tints->colors);
    /* A full replacement can detach storage still being read by the previous frame. */
    if (count == tints->count)
        glBufferData(GL_ARRAY_BUFFER, bytes, rgb, GL_STREAM_DRAW);
    else
        glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)(first * sizeof(*rgb)), bytes, rgb);
    tints->submitted_bytes += (uint64_t)bytes;
    return RENDER_OK;
}

void render_tints_deinit(render_tints_t *tints)
{
    if (!tints)
        return;
    if (tints->vao)
        glDeleteVertexArrays(1, &tints->vao);
    if (tints->poses)
        glDeleteBuffers(1, &tints->poses);
    if (tints->colors)
        glDeleteBuffers(1, &tints->colors);
    *tints = (render_tints_t){0};
}

void render_tints_base(render_tints_t *tints, size_t first)
{
    assert(tints && first < tints->count);
    size_t offset = first * sizeof(tint_pose_t);
    GLsizei stride = (GLsizei)sizeof(tint_pose_t);
    glBindBuffer(GL_ARRAY_BUFFER, tints->poses);
    glVertexAttribPointer(INSTANCE_ROOT, INSTANCE_COMPONENTS, GL_FLOAT, GL_FALSE, stride,
                          (const void *)offset);
    glVertexAttribPointer(INSTANCE_SCALE, 1, GL_FLOAT, GL_FALSE, stride,
                          (const void *)(offset + offsetof(tint_pose_t, scale)));
    glBindBuffer(GL_ARRAY_BUFFER, tints->colors);
    glVertexAttribPointer(INSTANCE_TINT, INSTANCE_RGB, GL_FLOAT, GL_FALSE, 0,
                          (const void *)(first * sizeof(vec3_t)));
    tints->first = first;
}

static bool tint_is_finite(vec3_t value)
{
    return isfinite(value.x) && isfinite(value.y) && isfinite(value.z);
}

static bool tint_pack(tint_pose_t *poses, vec3_t *colors, const instance_t *items, size_t count)
{
    assert(poses && colors && items && count);
    for (size_t i = 0; i < count; i++) {
        instance_t item = items[i];
        if (!tint_is_finite(item.position) || !tint_is_finite(item.tint) ||
            !isfinite(item.yaw_rad) || !isfinite(item.scale) || item.scale <= 0)
            return false;
        poses[i] = (tint_pose_t){item.position, item.yaw_rad, item.scale};
        colors[i] = item.tint;
    }
    return true;
}

static render_status_t tint_upload(render_tints_t *tints, const tint_pose_t *poses,
                                    const vec3_t *colors, size_t count)
{
    assert(tints && poses && colors && count);
    glGenVertexArrays(1, &tints->vao);
    glGenBuffers(1, &tints->poses);
    glGenBuffers(1, &tints->colors);
    if (!tints->vao || !tints->poses || !tints->colors) {
        render_tints_deinit(tints);
        return RENDER_ERR_GL;
    }
    tints->count = count;
    glBindVertexArray(tints->vao);
    glBindBuffer(GL_ARRAY_BUFFER, tints->poses);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(count * sizeof(*poses)), poses, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, tints->colors);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(count * sizeof(*colors)), colors, GL_DYNAMIC_DRAW);
    render_tints_base(tints, 0);
    for (GLuint slot = INSTANCE_ROOT; slot <= INSTANCE_TINT; slot++) {
        glEnableVertexAttribArray(slot);
        glVertexAttribDivisor(slot, 1);
    }
    glBindVertexArray(0);
    if (!render_device_is_ok()) {
        render_tints_deinit(tints);
        return RENDER_ERR_GL;
    }
    tints->submitted_bytes = count * sizeof(instance_t);
    return RENDER_OK;
}
