#include "nn3d/asset.h"
#include "cgltf.h"
#include "stb_image.h"
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Near equal quaternions, use the normalized linear limit of SLERP. */
static const float ASSET_LINEAR_DOT = 0.99995f;
enum { ASSET_MAX_PARTS = 1024, ASSET_COMPONENTS = 4 };

/* Read three adjacent components of a glTF vector. */
static vec3_t xyz(const float *p);
/* Accept only local relative filenames without URI escapes. */
static bool relative(const char *s);
/* Check access footprints before cgltf can read any binary data. */
static asset_status_t check(const asset_t *a);
/* Decode a material texture into owned pixels. */
static bool decode(asset_image_t *out, cgltf_texture_view t, const char *path);
/* Import a triangle primitive. asset_destroy owns partial results on failure. */
static asset_status_t part_load(asset_part_t *a, cgltf_primitive *p, cgltf_skin *skin,
                                const char *path);
/* Map a glTF node to its pose slot, or NN_NONE outside the selected scene. */
static size_t pose_index(const asset_t *a, const cgltf_node *node);
/* Append one reachable node, after its parent, to the internal hierarchy. */
static asset_status_t append_node(asset_t *a, const cgltf_node *node, size_t parent);
/* Choose the reachable nodes and mark the joints used by their skins. */
static asset_status_t select_scene(asset_t *a);
/* Reject invalid time sequences and unusable samples before playback. */
static bool valid_channels(const asset_t *a);
/* Load and validate a parsed asset before returning it to the caller. */
static asset_status_t load(asset_t *a, const char *path);
/* Read one validated key time in seconds. */
static float key(const cgltf_accessor *a, size_t i);
/* Linearly interpolate local translations or scales. */
static vec3_t lerp(vec3_t a, vec3_t b, float t);
/* Interpolate normalized rotations along the shorter spherical arc. */
static quat_t slerp(quat_t a, quat_t b, float t);
/* Read a local rotation that passed validation at load time. */
static quat_t rotation_key(const cgltf_accessor *output, size_t i);
/* Return the shortest signed angular displacement in radians. */
static float yaw_delta(float from, float to);
/* Wrap seconds into one cycle, leaving clamped playback to the channel sampler. */
static float wrap_time(float time, float duration);
/* Locate the last key at or before time, clamping to the first key. */
static size_t key_index(const cgltf_accessor *times, float time);
/* Accumulate turns across the rotation keys between two ordered local times. */
static double yaw_between(const cgltf_animation_sampler *s, float lo, float hi, float from,
                          float to);

static vec3_t xyz(const float *p) { return vec_make(p[0], p[1], p[2]); }
static bool relative(const char *s)
{
    return !s || (!strchr(s, ':') && !strchr(s, '%') && !strstr(s, "..") && !strchr(s, '\\') &&
                  *s != '/');
}
static asset_status_t check(const asset_t *a)
{
    cgltf_data *d = a->data;
    if (d->extensions_required_count)
        return ASSET_UNSUPPORTED;
    for (size_t i = 0; i < d->buffers_count; i++) {
        cgltf_buffer *b = d->buffers + i;
        if (b->size > 67108864)
            return ASSET_CAPACITY;
        if (!relative(b->uri)) {
            if (strncmp(b->uri, "data:", 5))
                return ASSET_UNSUPPORTED;
            const char *p = strstr(b->uri, ";base64,");
            if (!p || strlen(p + 8) < ((b->size + 2) / 3) * 4)
                return ASSET_INVALID;
        }
    }
    for (size_t i = 0; i < d->buffer_views_count; i++) {
        cgltf_buffer_view *v = d->buffer_views + i;
        if (v->has_meshopt_compression)
            return ASSET_UNSUPPORTED;
        if (!v->buffer || v->offset > v->buffer->size || v->size > v->buffer->size - v->offset)
            return ASSET_INVALID;
    }
    for (size_t i = 0; i < d->accessors_count; i++) {
        cgltf_accessor *v = d->accessors + i;
        if (v->is_sparse)
            return ASSET_UNSUPPORTED;
        size_t bytes = cgltf_calc_size(v->type, v->component_type),
               align = cgltf_component_size(v->component_type);
        if (!bytes || !align || !v->count || !v->buffer_view || v->stride < bytes ||
            v->stride % align || (v->offset + v->buffer_view->offset) % align ||
            v->offset > v->buffer_view->size || bytes > v->buffer_view->size - v->offset ||
            v->count - 1 > (v->buffer_view->size - v->offset - bytes) / v->stride)
            return ASSET_INVALID;
    }
    for (size_t i = 0; i < d->textures_count; i++)
        if (d->textures[i].has_basisu)
            return ASSET_UNSUPPORTED;
    for (size_t i = 0; i < d->images_count; i++) {
        cgltf_image *im = d->images + i;
        if (!relative(im->uri) || (im->mime_type && strstr(im->mime_type, "ktx")))
            return ASSET_UNSUPPORTED;
    }
    for (size_t i = 0; i < a->node_count; i++) {
        cgltf_node *node = d->nodes + a->order[i];
        cgltf_accessor *bind = node->skin ? node->skin->inverse_bind_matrices : NULL;
        if (bind && (bind->type != cgltf_type_mat4 || bind->count < node->skin->joints_count ||
                     bind->component_type != cgltf_component_type_r_32f))
            return ASSET_INVALID;
        if (node->has_matrix && (node->has_rotation || node->has_scale || node->has_translation))
            return ASSET_INVALID;
        if (node->has_rotation) {
            quat_t q = {xyz(node->rotation), node->rotation[ASSET_COMPONENTS - 1]};
            if (quat_normalize(&q, q))
                return ASSET_INVALID;
            node->rotation[0] = q.imaginary.x;
            node->rotation[1] = q.imaginary.y;
            node->rotation[2] = q.imaginary.z;
            node->rotation[ASSET_COMPONENTS - 1] = q.w;
        }
        mat4_t local;
        cgltf_node_transform_local(node, local.m);
        for (size_t j = 0; j < sizeof(local.m) / sizeof(*local.m); j++)
            if (!isfinite(local.m[j]))
                return ASSET_INVALID;
        if (node->mesh)
            for (size_t j = 0; j < node->mesh->primitives_count; j++) {
                cgltf_primitive *p = node->mesh->primitives + j;
                if (p->type != cgltf_primitive_type_triangles || p->has_draco_mesh_compression ||
                    p->targets_count)
                    return ASSET_UNSUPPORTED;
                if (!p->attributes_count ||
                    !cgltf_find_accessor(p, cgltf_attribute_type_position, 0))
                    return ASSET_INVALID;
            }
    }
    for (size_t i = 0; i < d->animations_count; i++)
        for (size_t j = 0; j < d->animations[i].channels_count; j++) {
            cgltf_animation_channel *c = d->animations[i].channels + j;
            cgltf_animation_sampler *s = c->sampler;
            if (!c->target_node || !s || !s->input || !s->output ||
                c->target_path == cgltf_animation_path_type_invalid ||
                s->input->type != cgltf_type_scalar ||
                s->input->component_type != cgltf_component_type_r_32f)
                return ASSET_INVALID;
            if (pose_index(a, c->target_node) == NN_NONE)
                continue;
            if (c->target_path == cgltf_animation_path_type_weights ||
                s->interpolation == cgltf_interpolation_type_cubic_spline ||
                c->target_node->has_matrix)
                return ASSET_UNSUPPORTED;
            if (s->input->count != s->output->count ||
                s->output->type != (c->target_path == cgltf_animation_path_type_rotation
                                        ? cgltf_type_vec4
                                        : cgltf_type_vec3))
                return ASSET_INVALID;
        }
    return ASSET_OK;
}
static bool decode(asset_image_t *out, cgltf_texture_view t, const char *path)
{
    if (!t.texture)
        return true;
    cgltf_image *im = t.texture->image;
    if (!im || t.texcoord != 0 || t.has_transform)
        return false;
    int channels;
    if (im->buffer_view) {
        const unsigned char *ptr = cgltf_buffer_view_data(im->buffer_view);
        int len = (int)im->buffer_view->size;
        if (!ptr || !stbi_info_from_memory(ptr, len, &out->w, &out->h, &channels) ||
            out->w > 4096 || out->h > 4096)
            return false;
        out->pixels = stbi_load_from_memory(ptr, len, &out->w, &out->h, &channels, 4);
    } else if (im->uri) {
        char file[1024];
        size_t prefix = strlen(path);
        while (prefix && path[prefix - 1] != '/' && path[prefix - 1] != '\\')
            prefix--;
        if (prefix + strlen(im->uri) >= sizeof(file))
            return false;
        memcpy(file, path, prefix);
        memcpy(file + prefix, im->uri, strlen(im->uri) + 1);
        if (!stbi_info(file, &out->w, &out->h, &channels) || out->w > 4096 || out->h > 4096)
            return false;
        out->pixels = stbi_load(file, &out->w, &out->h, &channels, 4);
    }
    return out->pixels != NULL;
}
static asset_status_t part_load(asset_part_t *a, cgltf_primitive *p, cgltf_skin *skin,
                                const char *path)
{
    const cgltf_accessor *pos = cgltf_find_accessor(p, cgltf_attribute_type_position, 0),
                         *nor = cgltf_find_accessor(p, cgltf_attribute_type_normal, 0),
                         *uv = cgltf_find_accessor(p, cgltf_attribute_type_texcoord, 0),
                         *tan = cgltf_find_accessor(p, cgltf_attribute_type_tangent, 0),
                         *joint = cgltf_find_accessor(p, cgltf_attribute_type_joints, 0),
                         *weight = cgltf_find_accessor(p, cgltf_attribute_type_weights, 0);
    if (!pos || pos->type != cgltf_type_vec3 || (nor && nor->type != cgltf_type_vec3) ||
        (uv && uv->type != cgltf_type_vec2) || (tan && tan->type != cgltf_type_vec4))
        return ASSET_INVALID;
    if (skin &&
        (!joint || !weight || joint->type != cgltf_type_vec4 || weight->type != cgltf_type_vec4))
        return ASSET_INVALID;
    mesh_cpu_t *m = &a->mesh;
    size_t n = m->vertex_count = pos->count;
    m->index_count = p->indices ? p->indices->count : n;
    if (n > 1000000 || m->index_count > 3000000 || m->index_count % 3)
        return ASSET_CAPACITY;
    m->vertices = calloc(n, sizeof(*m->vertices));
    m->indices = calloc(m->index_count, sizeof(uint32_t));
    a->extra = calloc(n, sizeof(*a->extra));
    if (!m->vertices || !m->indices || !a->extra)
        return ASSET_MEMORY;
    for (size_t i = 0; i < m->index_count; i++) {
        size_t v = p->indices ? cgltf_accessor_read_index(p->indices, i) : i;
        if (v >= n)
            return ASSET_INVALID;
        m->indices[i] = (uint32_t)v;
    }
    for (size_t i = 0; i < n; i++) {
        float x[3], y[3] = {0, 1, 0}, z[2] = {0}, t[4] = {0};
        if (!cgltf_accessor_read_float(pos, i, x, 3) ||
            (nor && !cgltf_accessor_read_float(nor, i, y, 3)) ||
            (uv && !cgltf_accessor_read_float(uv, i, z, 2)) ||
            (tan && !cgltf_accessor_read_float(tan, i, t, 4)))
            return ASSET_INVALID;
        m->vertices[i] = (mesh_vertex_t){x[0], x[1], x[2], y[0], y[1], y[2], z[0], z[1]};
        a->extra[i].tangent = (pipe_vec4_t){t[0], t[1], t[2], t[3]};
        if (skin) {
            float j[4], w[4];
            if (!cgltf_accessor_read_float(joint, i, j, 4) ||
                !cgltf_accessor_read_float(weight, i, w, 4))
                return ASSET_INVALID;
            float sum = 0;
            for (int k = 0; k < 4; k++) {
                if (!(j[k] >= 0 && j[k] < (float)skin->joints_count && floorf(j[k]) == j[k] &&
                      w[k] >= 0 && w[k] <= 1))
                    return ASSET_INVALID;
                sum += w[k];
            }
            if (!(sum > 0))
                return ASSET_INVALID;
            a->extra[i].joint = (pipe_vec4_t){j[0], j[1], j[2], j[3]};
            a->extra[i].weight = (pipe_vec4_t){w[0] / sum, w[1] / sum, w[2] / sum, w[3] / sum};
        }
    }
    if (!tan && !pipe_tangents(m, a->extra))
        return ASSET_INVALID;
    a->color = vec_make(1, 1, 1);
    a->surface = (pipe_surface_t){.pbr = true, .roughness = 1, .metallic = 1, .opacity = 1};
    cgltf_material *mat = p->material;
    if (!mat)
        return ASSET_OK;
    cgltf_pbr_metallic_roughness mr = mat->pbr_metallic_roughness;
    a->color = xyz(mr.base_color_factor);
    a->surface.opacity = mr.base_color_factor[3];
    a->surface.metallic = mr.metallic_factor;
    a->surface.roughness = mr.roughness_factor;
    a->surface.emission = xyz(mat->emissive_factor);
    a->surface.emissive_strength = 1;
    a->surface.blend = mat->alpha_mode == cgltf_alpha_mode_mask    ? PIPE_CUTOUT
                       : mat->alpha_mode == cgltf_alpha_mode_blend ? PIPE_BLEND
                                                                   : PIPE_OPAQUE;
    a->surface.cutoff = mat->alpha_cutoff;
    if (!decode(a->maps, mr.base_color_texture, path) ||
        !decode(a->maps + 1, mr.metallic_roughness_texture, path) ||
        !decode(a->maps + 2, mat->normal_texture, path) ||
        !decode(a->maps + 3, mat->emissive_texture, path))
        return ASSET_IO;
    return ASSET_OK;
}
void asset_destroy(asset_t *a)
{
    if (!a)
        return;
    for (size_t i = 0; i < a->part_count; i++) {
        asset_part_t *p = a->parts + i;
        mesh_cpu_deinit(&p->mesh);
        free(p->extra);
        for (size_t j = 0; j < PIPE_MAPS; j++)
            stbi_image_free(p->maps[j].pixels);
    }
    free(a->parts);
    cgltf_free(a->data);
    free(a);
}

static size_t pose_index(const asset_t *a, const cgltf_node *node)
{
    for (size_t i = 0; i < a->node_count; i++)
        if (a->data->nodes + a->order[i] == node)
            return i;
    return NN_NONE;
}

static asset_status_t append_node(asset_t *a, const cgltf_node *node, size_t parent)
{
    if (!node || pose_index(a, node) != NN_NONE)
        return ASSET_INVALID;
    if (a->node_count == PIPE_JOINTS)
        return ASSET_CAPACITY;
    a->order[a->node_count] = (size_t)(node - a->data->nodes);
    a->parents[a->node_count++] = parent;
    return ASSET_OK;
}

static asset_status_t select_scene(asset_t *a)
{
    const cgltf_data *d = a->data;
    const cgltf_scene *scene = d->scene;
    if (!scene && d->scenes_count)
        scene = d->scenes;
    size_t count = scene ? scene->nodes_count : d->nodes_count;
    for (size_t i = 0; i < count; i++) {
        const cgltf_node *node = scene ? scene->nodes[i] : d->nodes + i;
        if (!scene && node->parent)
            continue;
        asset_status_t err = append_node(a, node, NN_NONE);
        if (err)
            return err;
    }
    /* The queue grows as children are appended. Only reachable nodes count
       against the runtime pose limit, even when a file includes other scenes. */
    for (size_t i = 0; i < a->node_count; i++) {
        const cgltf_node *node = d->nodes + a->order[i];
        for (size_t j = 0; j < node->children_count; j++) {
            asset_status_t err = append_node(a, node->children[j], i);
            if (err)
                return err;
        }
    }
    for (size_t i = 0; i < a->node_count; i++) {
        const cgltf_skin *skin = d->nodes[a->order[i]].skin;
        if (!skin)
            continue;
        if (!skin->joints_count)
            return ASSET_INVALID;
        if (skin->joints_count > PIPE_JOINTS)
            return ASSET_CAPACITY;
        for (size_t j = 0; j < skin->joints_count; j++) {
            size_t k = pose_index(a, skin->joints[j]);
            if (k == NN_NONE)
                return ASSET_INVALID;
            a->joint[k] = true;
        }
    }
    return ASSET_OK;
}

static bool valid_channels(const asset_t *a)
{
    for (size_t i = 0; i < a->clips; i++) {
        const cgltf_animation *anim = a->data->animations + i;
        unsigned paths[PIPE_JOINTS] = {0};
        for (size_t j = 0; j < anim->channels_count; j++) {
            const cgltf_animation_channel *c = anim->channels + j;
            size_t node = pose_index(a, c->target_node);
            if (node == NN_NONE)
                continue;
            unsigned bit = 1u << c->target_path;
            if (paths[node] & bit)
                return false;
            paths[node] |= bit;
            const cgltf_animation_sampler *s = c->sampler;
            float last = 0;
            for (size_t k = 0; k < s->input->count; k++) {
                float time, v[ASSET_COMPONENTS] = {0};
                if (!cgltf_accessor_read_float(s->input, k, &time, 1) || !isfinite(time) ||
                    time < 0 || (k && time <= last) ||
                    !cgltf_accessor_read_float(s->output, k, v, ASSET_COMPONENTS))
                    return false;
                for (size_t l = 0; l < ASSET_COMPONENTS; l++)
                    if (!isfinite(v[l]))
                        return false;
                quat_t unit;
                if (c->target_path == cgltf_animation_path_type_rotation &&
                    quat_normalize(&unit, (quat_t){xyz(v), v[ASSET_COMPONENTS - 1]}))
                    return false;
                last = time;
            }
        }
    }
    return true;
}

static asset_status_t load(asset_t *a, const char *path)
{
    cgltf_options opt = {0};
    if (cgltf_parse_file(&opt, path, &a->data))
        return ASSET_INVALID;
    cgltf_data *d = a->data;
    asset_status_t err = select_scene(a);
    if (err)
        return err;
    err = check(a);
    if (err)
        return err;
    if (cgltf_load_buffers(&opt, d, path))
        return ASSET_IO;
    if (cgltf_validate(d))
        return ASSET_INVALID;
    a->clips = d->animations_count;
    if (!valid_channels(a))
        return ASSET_INVALID;
    size_t total = 0;
    for (size_t i = 0; i < a->node_count; i++) {
        const cgltf_mesh *mesh = d->nodes[a->order[i]].mesh;
        if (!mesh)
            continue;
        if (mesh->primitives_count > ASSET_MAX_PARTS - total)
            return ASSET_CAPACITY;
        total += mesh->primitives_count;
    }
    a->parts = calloc(total, sizeof(asset_part_t));
    if (total && !a->parts)
        return ASSET_MEMORY;
    for (size_t i = 0; i < a->node_count; i++) {
        cgltf_node *n = d->nodes + a->order[i];
        if (!n->mesh)
            continue;
        for (size_t j = 0; j < n->mesh->primitives_count; j++) {
            asset_part_t *p = a->parts + a->part_count++;
            p->node = i;
            err = part_load(p, n->mesh->primitives + j, n->skin, path);
            if (err)
                return err;
        }
    }
    asset_update(a, NULL);
    return ASSET_OK;
}
asset_status_t asset_create(asset_t **out, const char *path)
{
    if (!out || !path)
        return ASSET_INVALID;
    asset_t *a = calloc(1, sizeof(*a));
    if (!a)
        return ASSET_MEMORY;
    asset_status_t err = load(a, path);
    if (err) {
        asset_destroy(a);
        return err;
    }
    *out = a;
    return ASSET_OK;
}
asset_status_t asset_attach(asset_t *a, scene_t *s, size_t parent, size_t *slots, size_t *needed)
{
    if (!a || !s || !slots || !needed ||
        (parent != NN_NONE && (parent >= s->count || !s->nodes[parent].occupied)))
        return ASSET_INVALID;
    *needed = a->part_count;
    for (size_t i = 0; i < a->node_count; i++)
        if (!a->joint[i])
            (*needed)++;
    size_t available = SCENE_MAX_NODES - s->count;
    for (size_t i = parent == NN_NONE ? 0 : parent + 1; i < s->count; i++)
        if (!s->nodes[i].occupied)
            available++;
    if (*needed > available)
        return ASSET_CAPACITY;
    scene_t *copy = malloc(sizeof(*copy));
    if (!copy)
        return ASSET_MEMORY;
    *copy = *s;
    size_t ids[PIPE_JOINTS], parts[SCENE_MAX_NODES];
    mat4_t carry[PIPE_JOINTS];
    for (size_t i = 0; i < a->node_count; i++) {
        size_t k = a->parents[i];
        size_t ancestor = k == NN_NONE ? parent : ids[k];
        mat4_t local;
        cgltf_node_transform_local(a->data->nodes + a->order[i], local.m);
        if (k != NN_NONE && a->joint[k])
            local = mat_mul(carry[k], local);
        /* Only joints stay internal. A rigid child inherits the skipped rest
           transforms relative to the nearest retained scene ancestor. */
        if (a->joint[i]) {
            ids[i] = ancestor;
            carry[i] = local;
        } else if (scene_add(copy, ids + i, ancestor) || scene_set_local(copy, ids[i], local)) {
            free(copy);
            return ASSET_CAPACITY;
        }
    }
    for (size_t i = 0; i < a->part_count; i++) {
        size_t n = a->parts[i].node;
        if (scene_add(copy, parts + i, ids[n]) ||
            (a->joint[n] && scene_set_local(copy, parts[i], carry[n]))) {
            free(copy);
            return ASSET_CAPACITY;
        }
        copy->nodes[parts[i]].material.tint = a->parts[i].color;
    }
    scene_update(copy);
    *s = *copy;
    free(copy);
    memcpy(slots, parts, sizeof(*slots) * a->part_count);
    return ASSET_OK;
}
static float key(const cgltf_accessor *a, size_t i)
{
    float x = 0;
    cgltf_accessor_read_float(a, i, &x, 1);
    return x;
}
float asset_duration(const asset_t *a, size_t clip)
{
    if (!a || clip >= a->clips)
        return 0;
    cgltf_animation *anim = a->data->animations + clip;
    float max = 0;
    for (size_t i = 0; i < anim->channels_count; i++) {
        if (pose_index(a, anim->channels[i].target_node) == NN_NONE)
            continue;
        cgltf_accessor *acc = anim->channels[i].sampler->input;
        max = fmaxf(max, key(acc, acc->count - 1));
    }
    return max;
}
static vec3_t lerp(vec3_t a, vec3_t b, float t)
{
    return vec_add(vec_scale(a, 1 - t), vec_scale(b, t));
}

static quat_t slerp(quat_t a, quat_t b, float t)
{
    if (t == 0)
        return a;
    if (t == 1)
        return b;
    float dot = vec_dot(a.imaginary, b.imaginary) + a.w * b.w;
    if (fabsf(dot) >= ASSET_LINEAR_DOT)
        return quat_nlerp(a, b, t);
    float angle = acosf(fabsf(dot));
    float left = sinf((1 - t) * angle);
    float right = sinf(t * angle) * (dot < 0 ? -1 : 1);
    quat_t q = {vec_add(vec_scale(a.imaginary, left), vec_scale(b.imaginary, right)),
                left * a.w + right * b.w};
    /* Normalization includes the common 1 / sin(angle) factor. */
    return quat_normalize(&q, q) == QUAT_OK ? q : a;
}

static quat_t rotation_key(const cgltf_accessor *output, size_t i)
{
    float v[ASSET_COMPONENTS];
    cgltf_accessor_read_float(output, i, v, ASSET_COMPONENTS);
    quat_t q = {xyz(v), v[ASSET_COMPONENTS - 1]};
    quat_normalize(&q, q);
    return q;
}

void asset_mix(asset_pose_t *out, const asset_pose_t *a, const asset_pose_t *b, size_t n, float t)
{
    t = vec_clampf(t, 0, 1);
    for (size_t i = 0; i < n; i++)
        out[i] = t == 0 ? a[i]
                 : t == 1
                     ? b[i]
                     : (asset_pose_t){lerp(a[i].pos, b[i].pos, t), lerp(a[i].scale, b[i].scale, t),
                                      slerp(a[i].rot, b[i].rot, t)};
}
float asset_fade(float elapsed, float duration)
{
    float t = duration > 0 ? vec_clampf(elapsed / duration, 0, 1) : 1;
    return t * t * (3 - 2 * t);
}
static float yaw_delta(float from, float to)
{
    return atan2f(sinf(to - from), cosf(to - from));
}

vec3_t asset_extract(asset_pose_t prev, asset_pose_t *now)
{
    vec3_t delta = vec_sub(now->pos, prev.pos);
    float yaw = quat_euler(now->rot).y;
    now->pos.x = now->pos.z = 0;
    now->rot = quat_mul(quat_from_euler(vec_make(0, -yaw, 0)), now->rot);
    delta.y = yaw_delta(quat_euler(prev.rot).y, yaw);
    return delta;
}

static float wrap_time(float time, float duration)
{
    if (duration <= 0)
        return time;
    float local = fmodf(time, duration);
    return local < 0 ? local + duration : local;
}

static size_t key_index(const cgltf_accessor *times, float time)
{
    size_t lo = 0, hi = times->count;
    while (hi - lo > 1) {
        size_t mid = lo + (hi - lo) / 2;
        if (key(times, mid) <= time)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

bool asset_sample(const asset_t *a, size_t clip, float time, bool loop, asset_pose_t *pose)
{
    if (!a || clip >= a->clips || !pose || !isfinite(time))
        return false;
    if (loop)
        time = wrap_time(time, asset_duration(a, clip));
    for (size_t i = 0; i < a->node_count; i++) {
        cgltf_node *n = a->data->nodes + a->order[i];
        pose[i] =
            (asset_pose_t){xyz(n->translation), xyz(n->scale), {xyz(n->rotation), n->rotation[3]}};
    }
    cgltf_animation *anim = a->data->animations + clip;
    for (size_t i = 0; i < anim->channels_count; i++) {
        cgltf_animation_channel *c = anim->channels + i;
        size_t node = pose_index(a, c->target_node);
        if (node == NN_NONE)
            continue;
        cgltf_animation_sampler *s = c->sampler;
        cgltf_accessor *x = s->input;
        size_t lo = key_index(x, time);
        size_t hi = lo + 1 < x->count ? lo + 1 : lo;
        float span = key(x, hi) - key(x, lo),
              t = s->interpolation == cgltf_interpolation_type_step || span <= 0
                      ? 0
                      : vec_clampf((time - key(x, lo)) / span, 0, 1);
        asset_pose_t *p = pose + node;
        if (c->target_path == cgltf_animation_path_type_rotation) {
            p->rot = slerp(rotation_key(s->output, lo), rotation_key(s->output, hi), t);
            continue;
        }
        float u[ASSET_COMPONENTS] = {0}, v[ASSET_COMPONENTS] = {0};
        if (!cgltf_accessor_read_float(s->output, lo, u, ASSET_COMPONENTS) ||
            !cgltf_accessor_read_float(s->output, hi, v, ASSET_COMPONENTS))
            return false;
        if (c->target_path == cgltf_animation_path_type_translation)
            p->pos = lerp(xyz(u), xyz(v), t);
        else
            p->scale = lerp(xyz(u), xyz(v), t);
    }
    return true;
}

static double yaw_between(const cgltf_animation_sampler *s, float lo, float hi, float from,
                          float to)
{
    double radians = 0;
    size_t i = key_index(s->input, lo) + 1;
    for (; i < s->input->count && key(s->input, i) < hi; i++) {
        float next = quat_euler(rotation_key(s->output, i)).y;
        radians += yaw_delta(from, next);
        from = next;
    }
    return radians + yaw_delta(from, to);
}

bool asset_sample_motion(const asset_t *a, size_t clip, size_t root, float previous, float current,
                         bool loop, asset_pose_t *pose, vec3_t *delta)
{
    if (!a || !delta || !pose || root >= a->node_count || clip >= a->clips ||
        !isfinite(previous) || !isfinite(current) || a->data->nodes[a->order[root]].has_matrix)
        return false;
    float duration = loop ? asset_duration(a, clip) : 0;
    float start = wrap_time(previous, duration), end = wrap_time(current, duration);
    if (!asset_sample(a, clip, start, false, pose))
        return false;
    asset_pose_t before = pose[root];
    if (!asset_sample(a, clip, end, false, pose))
        return false;
    asset_pose_t after = pose[root];
    bool reverse = current < previous;
    float lo = reverse ? end : start, hi = reverse ? start : end;
    float from = quat_euler(reverse ? after.rot : before.rot).y;
    float to = quat_euler(reverse ? before.rot : after.rot).y;
    double cycles = 0;
    if (duration > 0)
        cycles = floor((double)current / duration) - floor((double)previous / duration);
    double dx = (double)after.pos.x - before.pos.x, dz = (double)after.pos.z - before.pos.z;
    double yaw = 0;
    const cgltf_animation *anim = a->data->animations + clip;
    for (size_t i = 0; i < anim->channels_count; i++) {
        const cgltf_animation_channel *c = anim->channels + i;
        if (c->target_node != a->data->nodes + a->order[root])
            continue;
        const cgltf_animation_sampler *s = c->sampler;
        size_t last = s->output->count - 1;
        if (c->target_path == cgltf_animation_path_type_translation && cycles != 0) {
            float u[ASSET_COMPONENTS], v[ASSET_COMPONENTS];
            if (!cgltf_accessor_read_float(s->output, 0, u, ASSET_COMPONENTS) ||
                !cgltf_accessor_read_float(s->output, last, v, ASSET_COMPONENTS))
                return false;
            dx += cycles * ((double)v[0] - u[0]);
            dz += cycles * ((double)v[2] - u[2]);
        }
        if (c->target_path != cgltf_animation_path_type_rotation)
            continue;
        if (cycles == 0) {
            yaw = yaw_between(s, lo, hi, from, to);
        } else {
            /* Skip the discontinuity from the final key back to the first.
               Walking crossed keys preserves turns longer than half a circle. */
            float first_yaw = quat_euler(rotation_key(s->output, 0)).y;
            float last_yaw = quat_euler(rotation_key(s->output, last)).y;
            yaw = yaw_between(s, lo, duration, from, last_yaw) +
                  yaw_between(s, 0, hi, first_yaw, to);
            if (fabs(cycles) > 1)
                yaw += (fabs(cycles) - 1) * yaw_between(s, 0, duration, first_yaw, last_yaw);
        }
    }
    if (!(fabs(dx) <= FLT_MAX && fabs(dz) <= FLT_MAX && fabs(yaw) <= FLT_MAX))
        return false;
    asset_extract(before, pose + root);
    *delta = vec_make((float)dx, (float)(reverse ? -yaw : yaw), (float)dz);
    return true;
}

void asset_update(asset_t *a, const asset_pose_t *pose)
{
    for (size_t i = 0; i < a->node_count; i++) {
        size_t k = a->parents[i];
        mat4_t local;
        cgltf_node *n = a->data->nodes + a->order[i];
        if (!pose || n->has_matrix)
            cgltf_node_transform_local(n, local.m);
        else
            local = mat_mul(mat_translate(pose[i].pos),
                            mat_mul(quat_matrix(pose[i].rot), mat_scale(pose[i].scale)));
        a->world[i] = k == NN_NONE ? local : mat_mul(a->world[k], local);
    }
}
size_t asset_palette(const asset_t *a, size_t part, mat4_t *bones)
{
    if (!a || !bones || part >= a->part_count)
        return 0;
    size_t i = a->parts[part].node;
    cgltf_skin *s = a->data->nodes[a->order[i]].skin;
    if (!s)
        return 0;
    mat4_t inv = mat_identity();
    mat4_t m = a->world[i];
    vec3_t x = xyz(m.m), y = xyz(m.m + 4), z = xyz(m.m + 8);
    vec3_t rows[3] = {vec_cross(y, z), vec_cross(z, x), vec_cross(x, y)};
    float det = vec_dot(x, rows[0]);
    if (!(fabsf(det) > 1e-9f))
        return 0;
    for (int r = 0; r < 3; r++) {
        inv.m[r] = rows[r].x / det;
        inv.m[4 + r] = rows[r].y / det;
        inv.m[8 + r] = rows[r].z / det;
    }
    inv = mat_mul(inv, mat_translate(vec_scale(mat_translation(a->world[i]), -1)));
    for (size_t j = 0; j < s->joints_count; j++) {
        mat4_t bind = mat_identity();
        if (s->inverse_bind_matrices &&
            !cgltf_accessor_read_float(s->inverse_bind_matrices, j, bind.m, 16))
            return 0;
        size_t node = pose_index(a, s->joints[j]);
        if (node == NN_NONE)
            return 0;
        bones[j] = mat_mul(inv, mat_mul(a->world[node], bind));
    }
    return s->joints_count;
}
