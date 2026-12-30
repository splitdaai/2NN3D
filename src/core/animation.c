/* animation.c: borrowed joint and key arrays, fixed-step sampling and pose blending. */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <string.h>

#include "nn3d/animation.h"

static const float ANIM_UNIT_EPS = 1e-4f;
static const float ANIM_LINEAR_DOT = 0.9995f;
static const float ANIM_HALF = 0.5f;
static const float ANIM_REVERSE = -1.0f;
static const float ANIM_QUARTER_TURN = 1.57079633f;
static const double ANIM_TIME_EPS = 64 * DBL_EPSILON;

typedef struct {
    double from;
    double to;
    double wraps;
} anim_span_t;

/* Return the key interval covered by one fixed update, including any wraps. */
static anim_span_t anim_find_span(const anim_player_t *player, double dt_s);

/* Accumulate the tail, any full cycles and the head of a loop in constant cycle count. */
static anim_motion_t anim_measure_stride(const anim_clip_t *clip, anim_span_t span);

/* Ensure inverse bind transforms contain only finite entries. */
static bool anim_is_valid_matrix(mat4_t transform);

/* Detect a repeated channel path on the same joint. */
static bool anim_is_repeated(const anim_channel_t *channels, size_t index);

/* Bound the distance of any vertex after a joint transform. */
static float anim_bound_joint(mat4_t transform, float radius_m);

/* Turn through each root rotation key crossed by one non-wrapping interval. */
static float anim_turn_range(const anim_channel_t *channel, double from, double to);

/* Check the three components of a translation or scale. */
static bool anim_is_valid_vector(vec3_t value);

/* Check a unit quaternion, including finiteness. */
static bool anim_is_valid_rotation(quat_t q);

/* Check the borrowed time/value spans once when binding a clip. */
static bool anim_is_valid_channel(const anim_channel_t *channel);

/* Find the key at or before time_s, clamping to the first key. */
static size_t anim_find_key(const anim_channel_t *channel, double time_s);

/* Sample a single component. Hold endpoint values outside its key range. */
static anim_value_t anim_sample_key(const anim_channel_t *channel, double time_s);

/* Sample the components of one joint over its local rest transform. */
static void anim_apply_channel(anim_local_t *local, const anim_channel_t *channel, double time_s);

/* Linear interpolation between finite vectors. */
static vec3_t anim_lerp_vector(vec3_t a, vec3_t b, float t);

/* Shortest-arc spherical interpolation. Near parallel rotations use nlerp. */
static quat_t anim_slerp_rotation(quat_t a, quat_t b, float t);

/* Wrap to a positive playback interval or clamp to the last key. */
static double anim_resolve_time(double value, double duration, bool loop);

/* Extract motion across one non-wrapping span, visiting only the keys crossed. */
static anim_motion_t anim_sample_root(const anim_clip_t *clip, double from, double to);

/* Follow the sampled arc through ambiguous half turns. */
static float anim_measure_turn(quat_t a, quat_t b);

/* Signed shortest yaw from one orientation to another. */
static float anim_measure_yaw(quat_t a, quat_t b);

/* Subtract the current planar motion while preserving the root's rest offset. */
static void anim_anchor_root(anim_local_t *root, anim_local_t rest);

anim_status_t anim_skeleton_init(anim_skeleton_t *out, const anim_joint_t *joints, size_t count)
{
    if (out == NULL || joints == NULL || count == 0 || count > SIZE_MAX / sizeof(*joints))
        return ANIM_ERR_ARG;
    for (size_t i = 0; i < count; i++) {
        const anim_joint_t *joint = &joints[i];
        if ((joint->parent != NN_NONE && joint->parent >= i) ||
            !anim_is_valid_vector(joint->rest.position) ||
            !anim_is_valid_vector(joint->rest.scale) ||
            !anim_is_valid_rotation(joint->rest.rotation) ||
            !anim_is_valid_matrix(joint->inverse_bind))
            return ANIM_ERR_ARG;
    }
    *out = (anim_skeleton_t){.joints = joints, .count = count};
    return ANIM_OK;
}

anim_status_t anim_clip_init(anim_clip_t *out, anim_skeleton_t skeleton,
                             const anim_channel_t *channels, size_t count)
{
    if (!out || !skeleton.joints || !skeleton.count || (count && !channels) ||
        count > SIZE_MAX / sizeof(*channels))
        return ANIM_ERR_ARG;
    float duration = 0;
    for (size_t i = 0; i < count; i++) {
        const anim_channel_t *channel = &channels[i];
        if (channel->joint >= skeleton.count || !anim_is_valid_channel(channel) ||
            anim_is_repeated(channels, i))
            return ANIM_ERR_ARG;
        duration = fmaxf(duration, channel->times_s[channel->count - 1]);
    }
    *out = (anim_clip_t){
        .skeleton = skeleton, .channels = channels, .count = count, .duration_s = duration
    };
    return ANIM_OK;
}

anim_status_t anim_sample(const anim_clip_t *clip, anim_pose_t out, double time_s, bool loop)
{
    if (clip == NULL || clip->skeleton.joints == NULL || out.items == NULL || !isfinite(time_s))
        return ANIM_ERR_ARG;
    if (out.count < clip->skeleton.count)
        return ANIM_ERR_LIMIT;
    double time = anim_resolve_time(time_s, clip->duration_s, loop);
    for (size_t i = 0; i < clip->skeleton.count; i++)
        out.items[i] = clip->skeleton.joints[i].rest;
    for (size_t i = 0; i < clip->count; i++) {
        const anim_channel_t *c = &clip->channels[i];
        anim_apply_channel(&out.items[c->joint], c, time);
    }
    return ANIM_OK;
}

anim_status_t anim_step(anim_player_t *player, anim_pose_t out, anim_motion_t *motion,
                        double dt_s)
{
    if (!player || !player->clip || !isfinite(dt_s) || dt_s < 0)
        return ANIM_ERR_ARG;
    const anim_clip_t *clip = player->clip;
    if (!clip->skeleton.joints || !clip->skeleton.count || !isfinite(player->time_s) ||
        player->time_s < 0 || player->time_s > clip->duration_s)
        return ANIM_ERR_ARG;
    anim_span_t span = anim_find_span(player, dt_s);
    if (span.wraps > UINT32_MAX)
        return ANIM_ERR_LIMIT;
    anim_motion_t delta = {0};
    if (motion) {
        delta = anim_measure_stride(clip, span);
        if (!anim_is_valid_vector(delta.translation) || !isfinite(delta.yaw_rad))
            return ANIM_ERR_LIMIT;
    }
    anim_status_t status = anim_sample(clip, out, span.to, false);
    if (status != ANIM_OK)
        return status;
    if (motion) {
        anim_anchor_root(out.items, clip->skeleton.joints[0].rest);
        *motion = delta;
    }
    player->time_s = span.to;
    return ANIM_OK;
}

anim_status_t anim_blend(anim_pose_t out, const anim_local_t *a, const anim_local_t *b,
                         float weight)
{
    if (out.items == NULL || a == NULL || b == NULL || out.count == 0 ||
        out.count > SIZE_MAX / sizeof(*out.items) || !(weight >= 0 && weight <= 1))
        return ANIM_ERR_ARG;
    if (weight == 0 || weight == 1) {
        const anim_local_t *source = weight == 0 ? a : b;
        memmove(out.items, source, out.count * sizeof(*source));
        return ANIM_OK;
    }
    for (size_t i = 0; i < out.count; i++) {
        out.items[i] = (anim_local_t){
            .position = anim_lerp_vector(a[i].position, b[i].position, weight),
            .scale = anim_lerp_vector(a[i].scale, b[i].scale, weight),
            .rotation = anim_slerp_rotation(a[i].rotation, b[i].rotation, weight)
        };
    }
    return ANIM_OK;
}

anim_status_t anim_transition_begin(anim_transition_t *fade, anim_pose_t storage,
                                    const anim_local_t *displayed, anim_fade_t settings)
{
    if (!fade || !storage.items || !displayed || !storage.count ||
        storage.count > SIZE_MAX / sizeof(*storage.items) || !isfinite(settings.duration_s) ||
        settings.duration_s < 0 || settings.curve < EASE_LINEAR || settings.curve >= EASE_COUNT)
        return ANIM_ERR_ARG;
    memmove(storage.items, displayed, storage.count * sizeof(*storage.items));
    *fade = (anim_transition_t){
        .source = storage.items, .count = storage.count, .duration_s = settings.duration_s,
        .curve = settings.curve, .weight = settings.duration_s == 0 ? 1.0f : 0.0f
    };
    return ANIM_OK;
}

anim_status_t anim_transition_step(anim_transition_t *fade, anim_local_t *out,
                                   const anim_local_t *target, float dt_s)
{
    if (fade == NULL || out == NULL || out == fade->source ||
        !isfinite(dt_s) || dt_s < 0)
        return ANIM_ERR_ARG;
    double elapsed = fmin(fade->elapsed_s + dt_s, fade->duration_s);
    float progress = fade->duration_s > 0 ? (float)(elapsed / fade->duration_s) : 1;
    float t = vec_clampf(ease_eval(fade->curve, progress), 0, 1);
    anim_pose_t result = {.items = out, .count = fade->count};
    anim_status_t status = anim_blend(result, fade->source, target, t);
    if (status == ANIM_OK) {
        fade->elapsed_s = elapsed;
        fade->weight = t;
    }
    return status;
}

anim_status_t anim_build_palette(anim_skeleton_t skeleton, anim_palette_t out,
                                 const anim_local_t *pose)
{
    mat4_t *model = out.model;
    mat4_t *skin = out.skin;
    if (pose == NULL || model == NULL || skin == NULL || model == skin ||
        skeleton.joints == NULL || skeleton.count == 0)
        return ANIM_ERR_ARG;
    if (out.capacity < skeleton.count)
        return ANIM_ERR_LIMIT;
    for (size_t i = 0; i < skeleton.count; i++) {
        const anim_joint_t *joint = &skeleton.joints[i];
        mat4_t local = quat_matrix_trs(pose[i].position, pose[i].rotation, pose[i].scale);
        model[i] = joint->parent == NN_NONE ? local : mat_mul(model[joint->parent], local);
        skin[i] = mat_mul(model[i], joint->inverse_bind);
    }
    return ANIM_OK;
}

anim_status_t anim_bake_loop(const anim_clip_t *clip, size_t samples, anim_bake_t out)
{
    if (!clip || !clip->skeleton.joints || !clip->skeleton.count || !clip->channels ||
        !clip->count || !isfinite(clip->duration_s) || clip->duration_s <= 0 || !samples ||
        !out.local || !out.model || !out.skin || out.model == out.skin)
        return ANIM_ERR_ARG;
    size_t joints = clip->skeleton.count;
    if (joints > out.joint_capacity || samples > out.matrix_capacity / joints ||
        samples > SIZE_MAX / sizeof(*out.skin) / joints)
        return ANIM_ERR_LIMIT;
    anim_pose_t pose = {.items = out.local, .count = joints};
    for (size_t i = 0; i < samples; ++i) {
        /* Match float key times without rounding the last sample onto the loop seam. */
        double time = (double)clip->duration_s * (double)i / (double)samples;
        float key = (float)time;
        anim_status_t status = anim_sample(clip, pose, key < clip->duration_s ? key : time, true);
        if (status != ANIM_OK)
            return status;
        anim_palette_t palette = {out.model, out.skin + i * joints, joints};
        status = anim_build_palette(clip->skeleton, palette, out.local);
        if (status != ANIM_OK)
            return status;
    }
    return ANIM_OK;
}

anim_status_t anim_normalize_weights(anim_weights_t *vertex, size_t joint_count)
{
    if (vertex == NULL || joint_count == 0)
        return ANIM_ERR_ARG;
    double sum = 0;
    for (size_t i = 0; i < ANIM_INFLUENCES; i++) {
        float weight = vertex->weights[i];
        if (vertex->joints[i] >= joint_count || !isfinite(weight) || weight < 0)
            return ANIM_ERR_ARG;
        sum += weight;
    }
    if (sum == 0)
        return ANIM_ERR_ARG;
    for (size_t i = 0; i < ANIM_INFLUENCES; i++)
        vertex->weights[i] = (float)(vertex->weights[i] / sum);
    return ANIM_OK;
}

float anim_compute_radius(float radius_m, const mat4_t *skin, size_t count)
{
    if (skin == NULL || count == 0)
        return radius_m;
    float radius = 0;
    for (size_t i = 0; i < count; i++)
        radius = fmaxf(radius, anim_bound_joint(skin[i], radius_m));
    return radius;
}

static anim_span_t anim_find_span(const anim_player_t *player, double dt_s)
{
    assert(player && player->clip && dt_s >= 0);
    const anim_clip_t *clip = player->clip;
    double duration = clip->duration_s;
    double elapsed = player->time_s + dt_s;
    double end = anim_resolve_time(elapsed, duration, player->loop);
    double wraps = player->loop && duration > 0 ? round((elapsed - end) / duration) : 0;
    /* Match float keys after repeated additions, preserving tiny intentional steps. */
    if (player->time_s > 0 && dt_s > ANIM_TIME_EPS * duration) {
        double key = (float)end;
        if (fabs(end - key) <= ANIM_TIME_EPS * end)
            end = key;
        if (player->loop && end == duration) {
            end = 0;
            wraps++;
        } else if (wraps > 0 && end <= ANIM_TIME_EPS * duration) {
            end = 0;
        }
    }
    return (anim_span_t){.from = player->time_s, .to = end, .wraps = wraps};
}

static anim_motion_t anim_measure_stride(const anim_clip_t *clip, anim_span_t span)
{
    assert(clip && span.wraps >= 0);
    if (span.wraps == 0)
        return anim_sample_root(clip, span.from, span.to);
    anim_motion_t delta = anim_sample_root(clip, span.from, clip->duration_s);
    anim_motion_t tail = anim_sample_root(clip, 0, span.to);
    delta.translation = vec_add(delta.translation, tail.translation);
    delta.yaw_rad += tail.yaw_rad;
    if (span.wraps > 1) {
        anim_motion_t cycle = anim_sample_root(clip, 0, clip->duration_s);
        float extra = (float)(span.wraps - 1);
        delta.translation = vec_add(delta.translation, vec_scale(cycle.translation, extra));
        delta.yaw_rad += cycle.yaw_rad * extra;
    }
    return delta;
}

static bool anim_is_valid_matrix(mat4_t transform)
{
    for (size_t i = 0; i < MAT_FLOATS; ++i) {
        if (!isfinite(transform.m[i]))
            return false;
    }
    return true;
}

static bool anim_is_repeated(const anim_channel_t *channels, size_t index)
{
    assert(channels);
    const anim_channel_t *candidate = &channels[index];
    for (size_t i = 0; i < index; ++i) {
        if (channels[i].joint == candidate->joint && channels[i].path == candidate->path)
            return true;
    }
    return false;
}

static float anim_bound_joint(mat4_t transform, float radius_m)
{
    /* The maximum row sum of M^T M bounds squared stretch. Nonnegative
     * normalized weights keep the blended point inside the largest sphere. */
    vec3_t x = mat_right(transform);
    vec3_t y = mat_up_axis(transform);
    vec3_t z = mat_forward(transform);
    float xy = fabsf(vec_dot(x, y));
    float xz = fabsf(vec_dot(x, z));
    float yz = fabsf(vec_dot(y, z));
    float a = vec_dot(x, x) + xy + xz;
    float b = vec_dot(y, y) + xy + yz;
    float c = vec_dot(z, z) + xz + yz;
    float stretch = sqrtf(fmaxf(a, fmaxf(b, c)));
    return vec_length(mat_translation(transform)) + radius_m * stretch;
}

static float anim_turn_range(const anim_channel_t *channel, double from, double to)
{
    assert(channel && channel->path == ANIM_ROTATION);
    quat_t previous = anim_sample_key(channel, from).rotation;
    double yaw = 0;
    size_t next = anim_find_key(channel, from) + 1;
    for (size_t k = next; k < channel->count && channel->times_s[k] < to; k++) {
        quat_t current = channel->values[k].rotation;
        yaw += anim_measure_turn(previous, current);
        previous = current;
    }
    return (float)(yaw + anim_measure_turn(previous, anim_sample_key(channel, to).rotation));
}

static bool anim_is_valid_vector(vec3_t value)
{
    return isfinite(value.x) && isfinite(value.y) && isfinite(value.z);
}

static bool anim_is_valid_rotation(quat_t q)
{
    float norm = vec_dot(q.imaginary, q.imaginary) + q.w * q.w;
    return fabsf(norm - 1) <= ANIM_UNIT_EPS;
}

static bool anim_is_valid_channel(const anim_channel_t *channel)
{
    if (channel->times_s == NULL || channel->values == NULL || channel->count == 0 ||
        channel->count > SIZE_MAX / sizeof(*channel->values) ||
        channel->path < ANIM_TRANSLATION || channel->path > ANIM_SCALE ||
        (channel->interpolation != ANIM_STEP && channel->interpolation != ANIM_LINEAR))
        return false;
    for (size_t i = 0; i < channel->count; i++) {
        float key = channel->times_s[i];
        if ((!isfinite(key) || key < 0) || (i > 0 && key <= channel->times_s[i - 1]))
            return false;
        anim_value_t v = channel->values[i];
        if (channel->path == ANIM_ROTATION ? !anim_is_valid_rotation(v.rotation)
                                           : !anim_is_valid_vector(v.vector))
            return false;
    }
    return true;
}

static size_t anim_find_key(const anim_channel_t *channel, double time_s)
{
    assert(channel && channel->times_s && channel->count);
    const float *times = channel->times_s;
    size_t first = 0;
    size_t last = channel->count - 1;
    if (time_s <= times[first])
        return first;
    if (time_s >= times[last])
        return last;
    while (last - first > 1) {
        size_t middle = first + ((last - first) >> 1);
        if (times[middle] <= time_s)
            first = middle;
        else
            last = middle;
    }
    return first;
}

static anim_value_t anim_sample_key(const anim_channel_t *channel, double time_s)
{
    const float *times = channel->times_s;
    size_t key = anim_find_key(channel, time_s);
    size_t next = key + 1;
    anim_value_t a = channel->values[key];
    if (channel->interpolation == ANIM_STEP || time_s <= times[key] || next == channel->count)
        return a;
    anim_value_t b = channel->values[next];
    float t = (float)((time_s - times[key]) / ((double)times[next] - times[key]));
    if (channel->path == ANIM_ROTATION)
        return (anim_value_t){.rotation = anim_slerp_rotation(a.rotation, b.rotation, t)};
    return (anim_value_t){.vector = anim_lerp_vector(a.vector, b.vector, t)};
}

static void anim_apply_channel(anim_local_t *local, const anim_channel_t *channel, double time_s)
{
    assert(local && channel);
    anim_value_t v = anim_sample_key(channel, time_s);
    if (channel->path == ANIM_ROTATION)
        local->rotation = v.rotation;
    else if (channel->path == ANIM_TRANSLATION)
        local->position = v.vector;
    else
        local->scale = v.vector;
}

static vec3_t anim_lerp_vector(vec3_t a, vec3_t b, float t)
{
    return vec_add(vec_scale(a, 1 - t), vec_scale(b, t));
}

static quat_t anim_slerp_rotation(quat_t a, quat_t b, float t)
{
    float dot = vec_dot(a.imaginary, b.imaginary) + a.w * b.w;
    if (dot < 0) {
        b.imaginary = vec_scale(b.imaginary, ANIM_REVERSE);
        b.w = -b.w;
        dot = -dot;
    }
    if (dot >= ANIM_LINEAR_DOT)
        return quat_nlerp(a, b, t);
    float angle = acosf(dot);
    float x = sinf((1 - t) * angle);
    float y = sinf(t * angle);
    quat_t q = {.imaginary = vec_add(vec_scale(a.imaginary, x), vec_scale(b.imaginary, y)),
                .w = x * a.w + y * b.w};
    quat_t normalized = quat_identity();
    quat_status_t status = quat_normalize(&normalized, q);
    return status == QUAT_OK ? normalized : a;
}

static double anim_resolve_time(double value, double duration, bool loop)
{
    if (!loop || duration == 0)
        return fmax(0, fmin(value, duration));
    double wrapped = fmod(value, duration);
    return wrapped < 0 ? wrapped + duration : wrapped;
}

static anim_motion_t anim_sample_root(const anim_clip_t *clip, double from, double to)
{
    anim_motion_t result = {0};
    if (from == to)
        return result;
    for (size_t i = 0; i < clip->count; i++) {
        const anim_channel_t *channel = &clip->channels[i];
        if (channel->joint != 0)
            continue;
        if (channel->path == ANIM_TRANSLATION) {
            vec3_t a = anim_sample_key(channel, from).vector;
            result.translation = vec_sub(anim_sample_key(channel, to).vector, a);
            result.translation.y = 0;
        } else if (channel->path == ANIM_ROTATION) {
            result.yaw_rad = anim_turn_range(channel, from, to);
        }
    }
    return result;
}

static float anim_measure_turn(quat_t a, quat_t b)
{
    float delta = anim_measure_yaw(a, b);
    if (fabsf(delta) <= ANIM_QUARTER_TURN)
        return delta;
    /* At exactly 180 degrees the endpoints alone do not select a yaw sign.
     * Use the same intermediate orientation that clip interpolation uses. */
    quat_t middle = anim_slerp_rotation(a, b, ANIM_HALF);
    return anim_measure_yaw(a, middle) + anim_measure_yaw(middle, b);
}

static float anim_measure_yaw(quat_t a, quat_t b)
{
    float delta = quat_euler(b).y - quat_euler(a).y;
    return atan2f(sinf(delta), cosf(delta));
}

static void anim_anchor_root(anim_local_t *root, anim_local_t rest)
{
    assert(root);
    root->position.x = rest.position.x;
    root->position.z = rest.position.z;
    float undo = anim_measure_yaw(root->rotation, rest.rotation);
    root->rotation = quat_mul(quat_from_euler(vec_make(0, undo, 0)), root->rotation);
}
