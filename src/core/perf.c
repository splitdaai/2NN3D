/* Owns fixed-capacity frame history and non-overlapping timestamped CPU scopes. */

#include <assert.h>
#include <math.h>
#include <string.h>

#include "nn3d/perf.h"

enum { PERF_MEDIAN_DIVISOR = 2, PERF_PERCENT = 100, PERF_TAIL_PERCENT = 5 };

/* True for an initialized, non-null history. */
static bool perf_is_ready(const perf_t *perf);

/* True for one of the recorded scope kinds. */
static bool perf_is_scope(perf_scope_t scope);

/* Removes the outgoing duration when full, then inserts the completed frame. */
static void perf_store(perf_t *perf);

/* Returns the first sorted position at or above value, or count at the end. */
static size_t perf_lower_bound(const uint64_t *sorted, size_t count, uint64_t value);

perf_status_t perf_init(perf_t *perf, size_t capacity, double hitch_multiple)
{
    if (perf == NULL || capacity == 0 || capacity > PERF_FRAME_CAPACITY ||
        !isfinite(hitch_multiple) || hitch_multiple <= 0)
        return PERF_ERR_ARG;
    *perf = (perf_t){ .capacity = capacity, .hitch_multiple = hitch_multiple };
    return PERF_OK;
}

perf_status_t perf_frame_begin(perf_t *perf, uint64_t now_ns)
{
    if (!perf_is_ready(perf))
        return PERF_ERR_ARG;
    if (perf->recording)
        return PERF_ERR_STATE;
    perf->current = (perf_frame_t){0};
    perf->start_ns = now_ns;
    perf->last_event_ns = now_ns;
    perf->scope = PERF_SCOPE_COUNT;
    perf->recording = true;
    return PERF_OK;
}

perf_status_t perf_scope_begin(perf_t *perf, perf_scope_t scope, uint64_t now_ns)
{
    if (!perf_is_ready(perf) || !perf_is_scope(scope))
        return PERF_ERR_ARG;
    if (!perf->recording || perf->scope != PERF_SCOPE_COUNT || now_ns < perf->last_event_ns)
        return PERF_ERR_STATE;
    perf->scope = scope;
    perf->last_event_ns = now_ns;
    return PERF_OK;
}

perf_status_t perf_scope_end(perf_t *perf, perf_scope_t scope, uint64_t now_ns)
{
    if (!perf_is_ready(perf) || !perf_is_scope(scope))
        return PERF_ERR_ARG;
    if (!perf->recording || perf->scope != scope || now_ns < perf->last_event_ns)
        return PERF_ERR_STATE;
    perf->current.scope_ns[scope] += now_ns - perf->last_event_ns;
    perf->last_event_ns = now_ns;
    perf->scope = PERF_SCOPE_COUNT;
    return PERF_OK;
}

perf_status_t perf_frame_end(perf_t *perf, uint64_t now_ns, size_t fixed_steps, perf_render_t draw)
{
    if (!perf_is_ready(perf))
        return PERF_ERR_ARG;
    if (!perf->recording || perf->scope != PERF_SCOPE_COUNT || now_ns < perf->last_event_ns)
        return PERF_ERR_STATE;
    perf->current.total_ns = now_ns - perf->start_ns;
    perf->current.fixed_steps = fixed_steps;
    perf->current.render = draw;
    perf_store(perf);
    perf->recording = false;
    return PERF_OK;
}

perf_status_t perf_summarize(const perf_t *perf, perf_summary_t *out)
{
    if (!perf_is_ready(perf) || out == NULL)
        return PERF_ERR_ARG;
    *out = (perf_summary_t){0};
    size_t count = perf->count;
    if (count == 0)
        return PERF_OK;
    const uint64_t *sorted = perf->sorted_ns;
    size_t middle = count / PERF_MEDIAN_DIVISOR;
    size_t lower = (count - 1) / PERF_MEDIAN_DIVISOR;
    out->median_ns = ((double)sorted[middle] + (double)sorted[lower]) / (double)PERF_MEDIAN_DIVISOR;
    /* ceil(0.95 * count) equals count - floor(5 * count / 100). */
    out->p95_ns = sorted[count - PERF_TAIL_PERCENT * count / PERF_PERCENT - 1];
    out->p99_ns = sorted[count - count / PERF_PERCENT - 1];
    out->worst_ns = sorted[count - 1];
    double threshold = out->median_ns * perf->hitch_multiple;
    double sum = 0;
    for (size_t i = 0; i < count; i++) {
        sum += (double)sorted[i];
        if ((double)sorted[i] > threshold)
            out->hitches++;
    }
    out->mean_ns = sum / (double)count;
    size_t last = perf->next == 0 ? perf->capacity - 1 : perf->next - 1;
    out->latest = perf->frames[last];
    size_t first = count < perf->capacity ? 0 : perf->next;
    for (size_t i = 0; i < count; ++i) {
        const perf_frame_t *frame = &perf->frames[(first + i) % perf->capacity];
        if (frame->total_ns == out->worst_ns) {
            out->worst_index = i;
            out->worst = *frame;
            break;
        }
    }
    return PERF_OK;
}

static bool perf_is_ready(const perf_t *perf)
{
    return perf != NULL && perf->capacity > 0 && perf->capacity <= PERF_FRAME_CAPACITY;
}

static bool perf_is_scope(perf_scope_t scope)
{
    return (unsigned)scope < PERF_SCOPE_COUNT;
}

static void perf_store(perf_t *perf)
{
    assert(perf->next < perf->capacity && perf->count <= perf->capacity);
    uint64_t *sorted = perf->sorted_ns;
    size_t count = perf->count;
    if (count == perf->capacity) {
        uint64_t outgoing = perf->frames[perf->next].total_ns;
        size_t pos = perf_lower_bound(sorted, count, outgoing);
        assert(pos < count && sorted[pos] == outgoing);
        count--;
        memmove(sorted + pos, sorted + pos + 1, (count - pos) * sizeof(*sorted));
    }
    uint64_t duration = perf->current.total_ns;
    size_t pos = perf_lower_bound(sorted, count, duration);
    memmove(sorted + pos + 1, sorted + pos, (count - pos) * sizeof(*sorted));
    sorted[pos] = duration;
    perf->frames[perf->next] = perf->current;
    perf->next = (perf->next + 1) % perf->capacity;
    perf->count = count + 1;
}

static size_t perf_lower_bound(const uint64_t *sorted, size_t count, uint64_t value)
{
    assert(sorted != NULL && count <= PERF_FRAME_CAPACITY);
    for (size_t i = 0; i < count; i++) {
        if (sorted[i] >= value)
            return i;
    }
    return count;
}
