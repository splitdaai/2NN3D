/* Presentation samples use simulation ticks, independent of the packet send rate. */
#include <assert.h>
#include <float.h>
#include <math.h>

#include "nn3d/replica.h"

static const double REPLICA_CLOCK_HALF_RTT = 0.5;
static const double REPLICA_CLOCK_SLEW = 0.05;

/* Check bounded indices before addressing the presentation ring. */
static bool replica_is_track(const replica_track_t *track);

/* Only finite vectors are valid for presentation. */
static bool replica_is_vector(vec3_t vector);

/* Reject invalid time scales before selecting a pair. */
static bool replica_is_playback(replica_playback_t playback);

/* Extrapolate from the newest sample for at most the configured interval. */
static replica_status_t replica_extrapolate(replica_pose_t *out, const replica_sample_t *latest,
                                            double target, replica_playback_t playback);

/* Blend bracketing poses unless a teleport requires holding the preceding one. */
static void replica_interpolate(replica_pose_t *out, const replica_sample_t *earlier,
                                const replica_sample_t *later, double target);

/* Blend finite endpoints without subtracting opposite large values. */
static vec3_t replica_mix(vec3_t a, vec3_t b, double alpha);

replica_status_t replica_observe(replica_clock_t *clock, uint32_t tick, double round_trip_ticks)
{
    if (clock == NULL || !isfinite(round_trip_ticks) || round_trip_ticks < 0 ||
        round_trip_ticks > INT32_MAX)
        return REPLICA_ERR_ARG;
    uint32_t advance = tick - clock->latest;
    if (clock->valid && (advance == 0 || advance > INT32_MAX))
        return REPLICA_ERR_ORDER;
    clock->observed = clock->valid ? clock->observed + advance : tick;
    clock->latest = tick;
    double arrival = clock->observed + round_trip_ticks * REPLICA_CLOCK_HALF_RTT;
    /* Only skip ahead across a gap larger than the baseline history. A fast client
     * always slows down instead of reversing its presentation timeline. */
    if (!clock->valid || arrival - clock->estimate > (double)SNAPSHOT_HISTORY)
        clock->estimate = arrival;
    clock->correction = arrival - clock->estimate;
    clock->valid = true;
    return REPLICA_OK;
}

replica_status_t replica_advance_clock(replica_clock_t *clock, double elapsed_ticks)
{
    if (clock == NULL || !clock->valid || !isfinite(elapsed_ticks) ||
        elapsed_ticks < 0 || elapsed_ticks > INT32_MAX)
        return REPLICA_ERR_ARG;
    double limit = REPLICA_CLOCK_SLEW * elapsed_ticks;
    double correction = fmax(-limit, fmin(limit, clock->correction));
    clock->estimate += elapsed_ticks + correction;
    clock->correction -= correction;
    return REPLICA_OK;
}

replica_status_t replica_push(replica_track_t *track, double observed, const replica_pose_t *pose)
{
    if (track == NULL || pose == NULL || !replica_is_track(track) ||
        !isfinite(observed) || observed < 0 ||
        pose->teleport > 1 || !replica_is_vector(pose->position) ||
        !replica_is_vector(pose->velocity))
        return REPLICA_ERR_ARG;
    size_t prior = (track->next + SNAPSHOT_HISTORY - 1) % SNAPSHOT_HISTORY;
    if (track->count > 0 && observed <= track->samples[prior].tick)
        return REPLICA_ERR_ORDER;
    replica_pose_t copy = *pose;
    if (quat_normalize(&copy.rotation, pose->rotation) != QUAT_OK)
        return REPLICA_ERR_VALUE;
    track->samples[track->next] = (replica_sample_t){.pose = copy, .tick = observed};
    track->next = (track->next + 1) % SNAPSHOT_HISTORY;
    if (track->count < SNAPSHOT_HISTORY)
        track->count++;
    return REPLICA_OK;
}

replica_status_t replica_sample(const replica_track_t *track, replica_pose_t *out,
                                replica_playback_t playback, double estimate)
{
    if (!out || !replica_is_track(track) || !isfinite(estimate) || !replica_is_playback(playback))
        return REPLICA_ERR_ARG;
    if (!track->count)
        return REPLICA_ERR_ORDER;
    const double target = estimate - playback.delay_ticks;
    const replica_sample_t *later = NULL;
    for (size_t age = 1; age <= track->count; age++) {
        size_t index = (track->next + SNAPSHOT_HISTORY - age) % SNAPSHOT_HISTORY;
        const replica_sample_t *earlier = &track->samples[index];
        if (earlier->tick > target) {
            later = earlier;
            continue;
        }
        if (!later)
            return replica_extrapolate(out, earlier, target, playback);
        replica_interpolate(out, earlier, later, target);
        return REPLICA_OK;
    }
    assert(later);
    *out = later->pose;
    return REPLICA_OK;
}

static bool replica_is_track(const replica_track_t *track)
{
    return track && track->count <= SNAPSHOT_HISTORY && track->next < SNAPSHOT_HISTORY;
}

static bool replica_is_vector(vec3_t vector)
{
    return isfinite(vector.x) && isfinite(vector.y) && isfinite(vector.z);
}

static bool replica_is_playback(replica_playback_t playback)
{
    return isfinite(playback.delay_ticks) && playback.delay_ticks >= 0 &&
           isfinite(playback.ticks_per_second) && playback.ticks_per_second > 0 &&
           isfinite(playback.extrapolation_ticks) && playback.extrapolation_ticks >= 0;
}

static replica_status_t replica_extrapolate(replica_pose_t *out, const replica_sample_t *latest,
                                            double target, replica_playback_t playback)
{
    assert(out && latest);
    assert(target >= latest->tick && playback.ticks_per_second > 0);
    double elapsed = fmin(target - latest->tick, playback.extrapolation_ticks);
    double seconds = elapsed / playback.ticks_per_second;
    if (seconds > FLT_MAX)
        return REPLICA_ERR_RANGE;
    replica_pose_t result = latest->pose;
    result.position = vec_add(result.position, vec_scale(result.velocity, (float)seconds));
    if (!replica_is_vector(result.position))
        return REPLICA_ERR_RANGE;
    *out = result;
    return REPLICA_OK;
}

static void replica_interpolate(replica_pose_t *out, const replica_sample_t *earlier,
                                const replica_sample_t *later, double target)
{
    assert(out && earlier && later);
    assert(earlier->tick <= target && target < later->tick);
    replica_pose_t result = earlier->pose;
    if (!later->pose.teleport) {
        double alpha = (target - earlier->tick) / (later->tick - earlier->tick);
        result.position = replica_mix(result.position, later->pose.position, alpha);
        result.velocity = replica_mix(result.velocity, later->pose.velocity, alpha);
        result.rotation = quat_nlerp(result.rotation, later->pose.rotation, (float)alpha);
    }
    *out = result;
}

static vec3_t replica_mix(vec3_t a, vec3_t b, double alpha)
{
    assert(alpha >= 0 && alpha <= 1);
    double beta = 1 - alpha;
    return vec_make((float)(beta * a.x + alpha * b.x),
                    (float)(beta * a.y + alpha * b.y),
                    (float)(beta * a.z + alpha * b.z));
}
