/* Checks each renderer switch against the same bypass image at a fixed camera pose. */

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gpu.h"

enum { GPU_SHADOW_X = 188, GPU_SHADOW_Y = 90, GPU_MIN_RED_DROP = 4 };

typedef struct {
    const char *name;
    unsigned effect;
} gpu_switch_t;

/* Each row enables just one effect. GPU_OFF is their common bypass. */
static const gpu_switch_t GPU_SWITCHES[] = {
    { "shadows", GPU_SHADOW },
    { "filtered shadows", GPU_SHADOW | GPU_FILTER },
    { "fog", GPU_FOG },
    { "post-processing", GPU_POST }
};

typedef struct {
    size_t x;
    size_t y;
    size_t width;
    size_t height;
} gpu_patch_t;

typedef struct {
    size_t changed;
    size_t partial;
} gpu_patch_counts_t;

/* Bottom-left coordinates. The crest patch straddles the terrain silhouette. */
static const gpu_patch_t GPU_SLOPE = { .x = 65, .y = 63, .width = 28, .height = 12 };
static const gpu_patch_t GPU_CREST = { .x = 52, .y = 99, .width = 42, .height = 36 };
/* The block's shadow crosses this uniformly lit patch to the right of the block. */
static const gpu_patch_t GPU_EDGE = { .x = 174, .y = 76, .width = 44, .height = 32 };
static const vec3_t GPU_LUMA = { 0.2126f, 0.7152f, 0.0722f };

/* Exercises every switch, then restores bypass at this viewport size. */
static gpu_status_t gpu_check_size(game_t *game, unsigned divisor);

/* Checks every submission counter from the bypass capture, including disabled GPU timing. */
static bool gpu_check_bypass_stats(const perf_render_t *stats);

/* Reports the actual and expected values of one named bypass metric. */
static bool gpu_expect_count(const char *label, uint64_t actual, uint64_t expected);

/* Checks one independent enabled capture against the previously captured bypass. */
static gpu_status_t gpu_check_switch(game_t *game, gpu_switch_t feature, unsigned divisor);

/* Checks that a named metric meets its condition. Logs the measured count on every platform. */
static bool gpu_report(const char *label, bool passed, size_t count);

/* Counts unequal RGBA pixels over the active part of the frame. */
static size_t gpu_changed(const gpu_frame_t *before, const gpu_frame_t *after, size_t count);

/* Measures one projected patch relative to the fully shadowed sample. */
static gpu_patch_counts_t gpu_measure_patch(const game_t *game, gpu_patch_t patch,
                                            unsigned divisor, size_t sample);

/* True for a matching receiver whose red channel lies strictly between lit and dark. */
static bool gpu_is_partial_shadow(const game_t *game, size_t idx, size_t sample);

/* Checks open receivers and the interior and edge of the block's cast shadow. */
static bool gpu_check_shadow(const game_t *game, unsigned divisor, bool filtered);

/* Counts pixels that got brighter under a shadow. Only direct light may be removed. */
static size_t gpu_brighter_pixels(const game_t *game, size_t count);

/* Counts pixels whose neutral output disagrees with Rec. 709 luminance. */
static size_t gpu_gray_errors(const game_t *game, size_t count);

/* Reports the contents of the bypass image to reject a clear-only render. */
static bool gpu_has_geometry(const gpu_frame_t *frame, size_t count);

gpu_status_t gpu_check_switches(game_t *game)
{
    if (game == NULL)
        return GPU_ERR_ARG;
    /* The second size forces reallocation of the post framebuffer. */
    gpu_status_t full = gpu_check_size(game, 1);
    gpu_status_t half = gpu_check_size(game, GPU_HALF_SIZE_DIVISOR);
    return full != GPU_OK ? full : half;
}

static gpu_status_t gpu_check_size(game_t *game, unsigned divisor)
{
    assert(game != NULL && divisor > 0);
    printf("Viewport %u x %u\n", GPU_WIDTH / divisor, GPU_HEIGHT / divisor);
    gpu_status_t status = gpu_capture(game, &game->baseline, GPU_OFF, divisor);
    if (status != GPU_OK)
        return status;
    bool counters = gpu_check_bypass_stats(&game->renderer.stats);
    size_t pixels = GPU_PIXELS / (divisor * divisor);
    bool geometry = gpu_has_geometry(&game->baseline, pixels);
    gpu_status_t verdict = counters && geometry ? GPU_OK : GPU_ERR_PICTURE;
    for (size_t i = 0; i < sizeof(GPU_SWITCHES) / sizeof(GPU_SWITCHES[0]); i++) {
        status = gpu_check_switch(game, GPU_SWITCHES[i], divisor);
        if (status != GPU_OK) {
            fprintf(stderr, "FAIL %s at divisor %u (status %d)\n",
                    GPU_SWITCHES[i].name, divisor, status);
            verdict = status;
        }
    }
    return verdict;
}

static bool gpu_check_bypass_stats(const perf_render_t *stats)
{
    assert(stats != NULL);
    bool draws = gpu_expect_count("draw calls", stats->draw_calls, 2);
    bool triangles = gpu_expect_count("triangles", stats->triangles, 24);
    bool programs = gpu_expect_count("program binds", stats->program_binds, 1);
    bool textures = gpu_expect_count("texture binds", stats->texture_binds, 2);
    bool timing = gpu_expect_count("GPU timing available", stats->gpu_available, 0);
    return draws && triangles && programs && textures && timing;
}

static bool gpu_expect_count(const char *label, uint64_t actual, uint64_t expected)
{
    assert(label != NULL);
    bool passed = actual == expected;
    printf("%s all off, %s (got %" PRIu64 ", expected %" PRIu64 ")\n",
           passed ? "PASS" : "FAIL", label, actual, expected);
    return passed;
}

static gpu_status_t gpu_check_switch(game_t *game, gpu_switch_t feature, unsigned divisor)
{
    assert(game != NULL && divisor > 0);
    gpu_status_t status = gpu_capture(game, &game->candidate, feature.effect, divisor);
    if (status != GPU_OK)
        return status;
    size_t pixels = GPU_PIXELS / (divisor * divisor);
    size_t changed = gpu_changed(&game->baseline, &game->candidate, pixels);
    bool passed = gpu_report(feature.name, changed > 0, changed);
    if (feature.effect & GPU_SHADOW)
        passed = gpu_check_shadow(game, divisor, (feature.effect & GPU_FILTER) != 0) && passed;
    if (feature.effect == GPU_POST) {
        size_t errors = gpu_gray_errors(game, pixels);
        passed = gpu_report("grayscale mismatches", errors == 0, errors) && passed;
    }
    /* Keep filtering selected to check that zero strength still bypasses the whole pass. */
    status = gpu_capture(game, &game->candidate, feature.effect & GPU_FILTER, divisor);
    if (status != GPU_OK)
        return status;
    if ((feature.effect & GPU_FILTER) && !gpu_check_bypass_stats(&game->renderer.stats))
        return GPU_ERR_PICTURE;
    size_t residual = gpu_changed(&game->baseline, &game->candidate, pixels);
    bool restored = gpu_report("repeat after bypass", residual == 0, residual);
    return passed && restored ? GPU_OK : GPU_ERR_PICTURE;
}

static bool gpu_report(const char *label, bool passed, size_t count)
{
    printf("%s %s (%zu)\n", passed ? "PASS" : "FAIL", label, count);
    return passed;
}

static size_t gpu_changed(const gpu_frame_t *before, const gpu_frame_t *after, size_t count)
{
    assert(before != NULL && after != NULL && count <= GPU_PIXELS);
    size_t changed = 0;
    for (size_t i = 0; i < count; i++) {
        if (memcmp(before->pixels[i], after->pixels[i], GPU_RGBA) != 0)
            changed++;
    }
    return changed;
}

static gpu_patch_counts_t gpu_measure_patch(const game_t *game, gpu_patch_t patch,
                                            unsigned divisor, size_t sample)
{
    assert(game != NULL && divisor > 0);
    assert(patch.x + patch.width <= GPU_WIDTH && patch.y + patch.height <= GPU_HEIGHT);
    gpu_patch_counts_t counts = {0};
    size_t right = (patch.x + patch.width) / divisor;
    size_t top = (patch.y + patch.height) / divisor;
    for (size_t y = patch.y / divisor; y < top; y++) {
        for (size_t x = patch.x / divisor; x < right; x++) {
            size_t idx = y * (GPU_WIDTH / divisor) + x;
            const uint8_t *before = game->baseline.pixels[idx];
            const uint8_t *after = game->candidate.pixels[idx];
            counts.changed += (size_t)(memcmp(before, after, GPU_RGBA) != 0);
            counts.partial += (size_t)gpu_is_partial_shadow(game, idx, sample);
        }
    }
    return counts;
}

static bool gpu_is_partial_shadow(const game_t *game, size_t idx, size_t sample)
{
    assert(game != NULL && sample < GPU_PIXELS && idx < GPU_PIXELS);
    int32_t lit = game->baseline.pixels[sample][0];
    int32_t dark = game->candidate.pixels[sample][0];
    int32_t red = game->candidate.pixels[idx][0];
    return game->baseline.pixels[idx][0] == lit && red > dark + 1 && red < lit - 1;
}

static bool gpu_check_shadow(const game_t *game, unsigned divisor, bool filtered)
{
    assert(game != NULL && divisor > 0);
    size_t sample = (GPU_SHADOW_Y / divisor) * (GPU_WIDTH / divisor) + GPU_SHADOW_X / divisor;
    size_t slope = gpu_measure_patch(game, GPU_SLOPE, divisor, sample).changed;
    size_t crest = gpu_measure_patch(game, GPU_CREST, divisor, sample).changed;
    size_t partial = gpu_measure_patch(game, GPU_EDGE, divisor, sample).partial;
    bool open = gpu_report("open slope changes", slope == 0, slope);
    bool edge = gpu_report("crest changes", crest == 0, crest);
    int32_t drop = game->baseline.pixels[sample][0] - game->candidate.pixels[sample][0];
    bool shade = gpu_report("cast shadow red drop", drop >= GPU_MIN_RED_DROP,
                            drop > 0 ? (size_t)drop : 0);
    bool softened = gpu_report("partial shadow pixels", (partial > 0) == filtered, partial);
    size_t brighter = gpu_brighter_pixels(game, GPU_PIXELS / (divisor * divisor));
    bool darkened = gpu_report("pixels brightened by shadows", brighter == 0, brighter);
    return open && edge && shade && softened && darkened;
}

static size_t gpu_brighter_pixels(const game_t *game, size_t count)
{
    assert(game != NULL && count <= GPU_PIXELS);
    size_t brighter = 0;
    for (size_t i = 0; i < count; i++) {
        const uint8_t *before = game->baseline.pixels[i];
        const uint8_t *after = game->candidate.pixels[i];
        if (after[0] > before[0] || after[1] > before[1] || after[2] > before[2])
            brighter++;
    }
    return brighter;
}

static size_t gpu_gray_errors(const game_t *game, size_t count)
{
    assert(game != NULL && count <= GPU_PIXELS);
    size_t errors = 0;
    for (size_t i = 0; i < count; i++) {
        const uint8_t *rgb = game->baseline.pixels[i];
        const uint8_t *gray = game->candidate.pixels[i];
        float expected = vec_dot(GPU_LUMA, vec_make(rgb[0], rgb[1], rgb[2]));
        if (gray[0] != gray[1] || gray[0] != gray[2] || fabsf(gray[0] - expected) > 2)
            errors++;
    }
    return errors;
}

static bool gpu_has_geometry(const gpu_frame_t *frame, size_t count)
{
    assert(frame != NULL && count > 0 && count <= GPU_PIXELS);
    const uint8_t *sky = frame->pixels[count - 1];
    size_t foreground = 0;
    for (size_t i = 0; i < count; i++) {
        if (memcmp(frame->pixels[i], sky, GPU_RGBA) != 0)
            foreground++;
    }
    return gpu_report("all off, foreground pixels", foreground > 0, foreground);
}
