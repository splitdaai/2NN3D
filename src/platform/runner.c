/* Native fixed-step playback under the same SDL callbacks as interactive games.
 * Callback adapters use the SDL game boundary's single GAME_ERR failure path. */
#ifndef __EMSCRIPTEN__
#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn3d/host.h"
#include "nn3d/path.h"
#include "nn3d/render.h"
#include "nn3d_revision.h"
#endif
#include "nn3d/runner.h"
#include "runner_internal.h"

#ifdef __EMSCRIPTEN__
/* File-driven recording is native only. Keep game registration portable. */
bool runner_requested(void)
{
    return false;
}

runner_status_t runner_configure(runner_config_t config)
{
    (void)config;
    return RUNNER_ERR_CONFIG;
}

runner_status_t runner_parse(int *argc, char **argv)
{
    (void)argc;
    (void)argv;
    return RUNNER_OK;
}

game_status_t runner_frame(game_t *game)
{
    (void)game;
    return GAME_ERR;
}

void runner_deinit(void)
{
}

#else

enum {
    RUNNER_OPTION = 1, RUNNER_FILE, RUNNER_CAPTURE, RUNNER_IDS, RUNNER_ARGC,
    RUNNER_DECIMAL = 10, RUNNER_GROWTH = 2, RUNNER_INITIAL = 256, RUNNER_MAX = 1048576,
    RUNNER_RGBA = 4, RUNNER_RGB = 3, RUNNER_CHUNK = 4096, RUNNER_SPACE = 32,
    RUNNER_INVENTORY_BYTES = 64 * 1024, RUNNER_INVENTORY_PATHS = 1024
};

static const uint64_t RUNNER_FNV_OFFSET = UINT64_C(14695981039346656037);
static const uint64_t RUNNER_FNV_PRIME = UINT64_C(1099511628211);

static const char *const RUNNER_ERRORS[] = {
    [RUNNER_ERR_CONFIG] = "RUNNER_ERR_CONFIG: no registered game configuration or input",
    [RUNNER_ERR_INVENTORY] = "RUNNER_ERR_INVENTORY: invalid or missing packaged file list",
    [RUNNER_ERR_ASSET] = "RUNNER_ERR_ASSET: cannot read packaged asset",
    [RUNNER_ERR_DUPLICATE_ASSET] = "RUNNER_ERR_DUPLICATE_ASSET: repeated asset",
    [RUNNER_ERR_ALLOC] = "RUNNER_ERR_ALLOC: cannot allocate playback storage",
    [RUNNER_ERR_FIXTURE] = "RUNNER_ERR_FIXTURE: empty, unreadable or incompatible recording",
    [RUNNER_ERR_WINDOW] = "RUNNER_ERR_WINDOW: empty drawable",
    [RUNNER_ERR_RESIZE] = "RUNNER_ERR_RESIZE: drawable size changed during playback",
    [RUNNER_ERR_MAP] = "RUNNER_ERR_MAP: cannot apply mapped input",
    [RUNNER_ERR_STEP] = "RUNNER_ERR_STEP: step callback failed",
    [RUNNER_ERR_DRAW] = "RUNNER_ERR_DRAW: draw callback failed",
    [RUNNER_ERR_HASH] = "RUNNER_ERR_HASH: hash callback failed",
    [RUNNER_ERR_CAPTURE] = "RUNNER_ERR_CAPTURE: cannot capture the final frame",
    [RUNNER_ERR_OUTPUT] = "RUNNER_ERR_OUTPUT: cannot write the run record"
};

typedef struct {
    uint64_t hash;
    uint64_t duration;
    uint64_t swap;
    uint64_t draws;
    uint64_t triangles;
} runner_sample_t;

/* Separate optional storage keeps old recordings and unprofiled games small. */
typedef struct {
    uint64_t step_ns;
    uint64_t draw_ns;
    uint64_t swap_ns;
    uint64_t gpu_ns;
    uint64_t program_binds;
    uint64_t texture_binds;
    uint64_t stream_bytes;
    uint64_t hud_draws;
    uint64_t hud_bytes;
    bool gpu_fresh;
} runner_detail_t;

/* Loaded only for games using the native staging inventory. */
typedef struct {
    char text[RUNNER_INVENTORY_BYTES];
    const char *names[RUNNER_INVENTORY_PATHS];
} runner_inventory_t;

/* A process owns one game. Borrow argv and the game configuration until SDL_AppQuit. */
static struct {
    const char *file;
    const char *capture;
    uint32_t ids[INPUT_MAX_ACTIONS];
    uint32_t count;
    runner_config_t config;
    replay_t replay;
    runner_sample_t *samples;
    runner_detail_t *details;
    size_t index;
    int32_t width;
    int32_t height;
    uint64_t initial;
    uint64_t *assets;
    runner_inventory_t *inventory;
} run;

/* Check the decimal IDs before the game creates its window. */
static runner_status_t runner_actions(const char *text);

/* Load the recording and hash the starting scene. Supply the path on asset errors. */
static runner_status_t runner_start(game_t *game, const char **failed_asset);

/* Require the recorded drawable size for every tick and the final capture. */
static bool runner_size_matches(void);

/* Measure one step through the swap, then record its counters and hash. */
static runner_status_t runner_tick(game_t *game);

/* Require distinct asset paths and include the scene in the inventory. */
static runner_status_t runner_assets(const char **failed_asset);

/* Read the native staging list without relying on a compiled-in directory snapshot. */
static runner_status_t runner_inventory(void);

/* Accept only nonempty, slash-separated names under the packaged assets directory. */
static bool runner_is_staged_path(const char *name);

/* Load the requested recording into bounded storage owned until runner_deinit. */
static runner_status_t runner_load(replay_config_t layout);

/* Hash actual packaged file bytes using FNV-1a 64. */
static runner_status_t runner_asset(uint64_t *out, const char *name);

/* Write the last rendered framebuffer as a top-down binary PPM. */
static runner_status_t runner_capture(void);

/* Escape a UTF-8 string for a JSON name or value. */
static void runner_string(const char *text);

/* Write the identity of the measured build. Check stream errors at the final flush. */
static void runner_identity(void);

/* Write the effective display options, simulation rate and ordered input map. */
static void runner_settings(void);

/* Append measured stage costs and counters, preserving absent GPU samples as null. */
static void runner_inspector(void);

/* Emit metadata and parallel measurement arrays after successful capture. */
static runner_status_t runner_report(void);

bool runner_requested(void)
{
    return run.file != NULL;
}

runner_status_t runner_parse(int *argc, char **argv)
{
    assert(argc && argv);
    assert(!runner_requested());
    if (*argc <= RUNNER_OPTION || strcmp(argv[RUNNER_OPTION], "--nn3d-replay") != 0)
        return RUNNER_OK;
    if (*argc < RUNNER_ARGC || !*argv[RUNNER_FILE] || !*argv[RUNNER_CAPTURE] ||
        runner_actions(argv[RUNNER_IDS]) != RUNNER_OK) {
        fputs("RUNNER_ERR_ARG: expected --nn3d-replay FILE CAPTURE.ppm ACTION_IDS "
              "with distinct comma-separated action IDs in range\n", stderr);
        return RUNNER_ERR_ARG;
    }
    run.file = argv[RUNNER_FILE];
    run.capture = argv[RUNNER_CAPTURE];
    *argc -= RUNNER_ARGC - 1;
    memmove(argv + 1, argv + RUNNER_ARGC, (size_t)(*argc - 1) * sizeof(*argv));
    argv[*argc] = NULL;
    return RUNNER_OK;
}

void runner_deinit(void)
{
    assert(run.index <= run.replay.count);
    free(run.replay.steps);
    free(run.samples);
    free(run.details);
    free(run.assets);
    free(run.inventory);
    memset(&run, 0, sizeof(run));
}

game_status_t runner_frame(game_t *game)
{
    assert(game);
    const char *path = NULL;
    runner_status_t status = run.index == 0 ? runner_start(game, &path) : RUNNER_OK;
    if (status == RUNNER_OK)
        status = runner_tick(game);
    if (status == RUNNER_OK && run.index < run.replay.count)
        return GAME_OK;
    if (status == RUNNER_OK && !runner_size_matches())
        status = RUNNER_ERR_RESIZE;
    if (status == RUNNER_OK && !run.config.callbacks->draw(game, run.width, run.height))
        status = RUNNER_ERR_DRAW;
    if (status == RUNNER_OK && !runner_size_matches())
        status = RUNNER_ERR_RESIZE;
    if (status == RUNNER_OK)
        status = runner_capture();
    if (status == RUNNER_OK)
        status = runner_report();
    if (status == RUNNER_OK)
        return GAME_DONE;
    if (status == RUNNER_ERR_FIXTURE)
        path = run.file;
    if (status == RUNNER_ERR_CAPTURE)
        path = run.capture;
    fprintf(stderr, "%s%s%s\n", RUNNER_ERRORS[status], path ? ": " : "", path ? path : "");
    return GAME_ERR;
}

static bool runner_size_matches(void)
{
    assert(run.config.window);
    int32_t width = 0;
    int32_t height = 0;
    window_drawable_size(run.config.window, &width, &height);
    return width == run.width && height == run.height;
}

static runner_status_t runner_tick(game_t *game)
{
    const runner_config_t *cfg = &run.config;
    const runner_callbacks_t *callbacks = cfg->callbacks;
    assert(game && callbacks && run.index < run.replay.count);
    if (!runner_size_matches())
        return RUNNER_ERR_RESIZE;
    replay_look_t look = {0};
    runner_sample_t *sample = &run.samples[run.index];
    uint64_t start = host_ticks_ns();
    replay_output_t out = { .input = game_input(game), .look = &look };
    replay_map_t map = { .actions = run.ids, .count = run.count };
    if (replay_apply_mapped(&run.replay, out, run.index, map) != REPLAY_OK)
        return RUNNER_ERR_MAP;
    if (!callbacks->step(game, run.replay.config.step_s, look))
        return RUNNER_ERR_STEP;
    uint64_t stepped = cfg->inspect ? host_ticks_ns() : 0;
    if (!callbacks->draw(game, run.width, run.height))
        return RUNNER_ERR_DRAW;
    uint64_t drawn = cfg->inspect ? host_ticks_ns() : 0;
    window_swap(cfg->window);
    sample->swap = host_ticks_ns();
    sample->duration = sample->swap - start;
    const perf_render_t *stats = cfg->stats;
    sample->draws = stats->draw_calls;
    sample->triangles = stats->triangles;
    if (cfg->inspect) {
        run.details[run.index] = (runner_detail_t){
            .step_ns = stepped - start, .draw_ns = drawn - stepped, .swap_ns = sample->swap - drawn,
            .gpu_ns = stats->gpu_ns, .gpu_fresh = stats->gpu_fresh && stats->gpu_available,
            .program_binds = stats->program_binds, .texture_binds = stats->texture_binds,
            .stream_bytes = stats->stream_bytes, .hud_draws = stats->hud_draws,
            .hud_bytes = stats->hud_bytes
        };
    }
    if (!callbacks->hash(game, &sample->hash))
        return RUNNER_ERR_HASH;
    run.index++;
    return RUNNER_OK;
}

static runner_status_t runner_actions(const char *text)
{
    assert(text);
    assert(run.count == 0);
    bool seen[INPUT_MAX_ACTIONS] = {false};
    for (uint32_t i = 0; i < INPUT_MAX_ACTIONS; i++) {
        if (*text < '0' || *text > '9')
            return RUNNER_ERR_ARG;
        char *end = NULL;
        unsigned long id = strtoul(text, &end, RUNNER_DECIMAL);
        if (id >= INPUT_MAX_ACTIONS || seen[id])
            return RUNNER_ERR_ARG;
        seen[id] = true;
        run.ids[i] = (uint32_t)id;
        if (*end == '\0') {
            run.count = i + 1;
            return RUNNER_OK;
        }
        if (*end != ',')
            return RUNNER_ERR_ARG;
        text = end + 1;
    }
    return RUNNER_ERR_ARG;
}

static runner_status_t runner_asset(uint64_t *out, const char *name)
{
    assert(out);
    char path[PATH_BYTES] = {0};
    if (!name || !*name || path_join(path, sizeof(path), host_base_path(), name) != PATH_OK)
        return RUNNER_ERR_ASSET;
    FILE *file = fopen(path, "rb");
    if (!file)
        return RUNNER_ERR_ASSET;
    uint64_t hash = RUNNER_FNV_OFFSET;
    uint8_t bytes[RUNNER_CHUNK] = {0};
    size_t count = 0;
    size_t remaining = SIZE_MAX;
    do {
        count = fread(bytes, 1, sizeof(bytes), file);
        remaining -= count;
        for (size_t i = 0; i < count; i++)
            hash = (hash ^ bytes[i]) * RUNNER_FNV_PRIME;
    } while (count == sizeof(bytes) && remaining >= sizeof(bytes));
    bool ok = feof(file) && !ferror(file);
    *out = hash;
    return fclose(file) == 0 && ok ? RUNNER_OK : RUNNER_ERR_ASSET;
}

static runner_status_t runner_start(game_t *game, const char **failed_asset)
{
    const runner_config_t *cfg = &run.config;
    assert(game && failed_asset);
    assert(!run.samples);
    if (!cfg->callbacks || !game_input(game))
        return RUNNER_ERR_CONFIG;
    window_drawable_size(cfg->window, &run.width, &run.height);
    if (run.width <= 0 || run.height <= 0)
        return RUNNER_ERR_WINDOW;
    if (!cfg->callbacks->hash(game, &run.initial))
        return RUNNER_ERR_HASH;
    runner_status_t status = runner_assets(failed_asset);
    if (status != RUNNER_OK)
        return status;
    replay_config_t layout = {.step_s = 1.0f / (float)cfg->simulation_hz, .actions = run.count};
    status = runner_load(layout);
    if (status != RUNNER_OK)
        return status;
    if (cfg->inspect) {
        run.details = calloc(run.replay.count, sizeof(*run.details));
        if (!run.details)
            return RUNNER_ERR_ALLOC;
    }
    run.samples = calloc(run.replay.count, sizeof(*run.samples));
    return run.samples ? RUNNER_OK : RUNNER_ERR_ALLOC;
}

static runner_status_t runner_assets(const char **failed_asset)
{
    const runner_config_t *cfg = &run.config;
    assert(failed_asset && cfg->scene);
    assert(!run.assets);
    if (cfg->inventory) {
        *failed_asset = cfg->inventory;
        runner_status_t status = runner_inventory();
        if (status != RUNNER_OK)
            return status;
        *failed_asset = NULL;
    }
    run.assets = calloc(cfg->asset_count, sizeof(*run.assets));
    if (!run.assets)
        return RUNNER_ERR_ALLOC;
    bool has_scene = false;
    for (size_t i = 0; i < cfg->asset_count; i++) {
        const char *name = cfg->assets[i];
        *failed_asset = name;
        runner_status_t status = runner_asset(&run.assets[i], name);
        if (status != RUNNER_OK)
            return status;
        for (size_t j = 0; j < i; j++) {
            if (strcmp(name, cfg->assets[j]) == 0)
                return RUNNER_ERR_DUPLICATE_ASSET;
        }
        if (strcmp(name, cfg->scene) == 0)
            has_scene = true;
    }
    *failed_asset = has_scene ? NULL : cfg->scene;
    return has_scene ? RUNNER_OK : RUNNER_ERR_ASSET;
}

static runner_status_t runner_inventory(void)
{
    assert(run.config.inventory && !run.inventory);
    char path[PATH_BYTES] = {0};
    if (path_join(path, sizeof(path), host_base_path(), run.config.inventory) != PATH_OK)
        return RUNNER_ERR_INVENTORY;
    run.inventory = malloc(sizeof(*run.inventory));
    if (!run.inventory)
        return RUNNER_ERR_ALLOC;
    char *text = run.inventory->text;
    size_t bytes = 0;
    if (host_read_file(text, &bytes, RUNNER_INVENTORY_BYTES, path) != HOST_OK ||
        !bytes || text[bytes - 1] != '\n' || memchr(text, '\0', bytes))
        return RUNNER_ERR_INVENTORY;
    size_t count = 0;
    char *name = text;
    for (size_t i = 0; i < bytes; i++) {
        if (text[i] != '\n')
            continue;
        text[i] = '\0';
        if (i && text[i - 1] == '\r')
            text[i - 1] = '\0';
        if (count == RUNNER_INVENTORY_PATHS || !runner_is_staged_path(name))
            return RUNNER_ERR_INVENTORY;
        run.inventory->names[count++] = name;
        name = text + i + 1;
    }
    run.config.assets = run.inventory->names;
    run.config.asset_count = count;
    return RUNNER_OK;
}

static bool runner_is_staged_path(const char *name)
{
    static const char prefix[] = "assets/";
    assert(name);
    if (strncmp(name, prefix, sizeof(prefix) - 1) != 0 || strpbrk(name, "\\:\r"))
        return false;
    size_t length = strlen(name);
    const char *part = name;
    for (size_t i = 0; i <= length; i++) {
        if (name[i] != '/' && name[i] != '\0')
            continue;
        size_t bytes = (size_t)(name + i - part);
        if (!bytes || (bytes == 1 && *part == '.') ||
            (bytes == sizeof("..") - 1 && memcmp(part, "..", bytes) == 0))
            return false;
        part = name + i + 1;
    }
    return true;
}

runner_status_t runner_configure(runner_config_t config)
{
    const runner_config_t *cfg = &config;
    const runner_callbacks_t *callbacks = cfg->callbacks;
    if (!runner_requested() || run.config.callbacks ||
        !cfg->window || !cfg->stats || !cfg->scene || !*cfg->scene || !cfg->simulation_hz ||
        !callbacks || !callbacks->step || !callbacks->draw || !callbacks->hash ||
        (cfg->setting_count && !cfg->settings))
        return RUNNER_ERR_CONFIG;
    if (cfg->inventory ? !*cfg->inventory || cfg->assets || cfg->asset_count :
                         !cfg->assets || !cfg->asset_count)
        return RUNNER_ERR_CONFIG;
    for (size_t i = 0; i < cfg->setting_count; i++) {
        const char *name = cfg->settings[i].name;
        if (!name || !*name || !isfinite(cfg->settings[i].value) ||
            strcmp(name, "simulation_hz") == 0)
            return RUNNER_ERR_CONFIG;
        for (size_t j = 0; j < i; j++) {
            if (strcmp(name, cfg->settings[j].name) == 0)
                return RUNNER_ERR_CONFIG;
        }
    }
    run.config = config;
    return RUNNER_OK;
}

static runner_status_t runner_load(replay_config_t layout)
{
    assert(run.file);
    assert(layout.actions == run.count);
    assert(!run.replay.steps);
    for (size_t capacity = RUNNER_INITIAL; capacity <= RUNNER_MAX; capacity *= RUNNER_GROWTH) {
        replay_step_t *steps = calloc(capacity, sizeof(*steps));
        if (!steps)
            return RUNNER_ERR_ALLOC;
        if (replay_init(&run.replay, steps, capacity, layout) != REPLAY_OK) {
            free(steps);
            return RUNNER_ERR_CONFIG;
        }
        replay_status_t status = replay_load(&run.replay, run.file);
        if (status != REPLAY_ERR_CAPACITY)
            return status == REPLAY_OK && run.replay.count ? RUNNER_OK : RUNNER_ERR_FIXTURE;
        free(run.replay.steps);
        run.replay.steps = NULL;
    }
    return RUNNER_ERR_FIXTURE;
}

static runner_status_t runner_capture(void)
{
    assert(run.capture);
    assert(run.width > 0 && run.height > 0);
    size_t width = (size_t)run.width;
    size_t height = (size_t)run.height;
    if (width > SIZE_MAX / RUNNER_RGBA / height)
        return RUNNER_ERR_CAPTURE;
    uint8_t *pixels = malloc(width * height * RUNNER_RGBA);
    if (!pixels)
        return RUNNER_ERR_ALLOC;
    if (render_read_rgba(pixels, run.width, run.height) != RENDER_OK || !render_device_is_ok()) {
        free(pixels);
        return RUNNER_ERR_CAPTURE;
    }
    FILE *file = fopen(run.capture, "wbx");
    bool ok = file && fprintf(file, "P6\n%zu %zu\n%d\n", width, height, UINT8_MAX) > 0;
    for (size_t y = height; ok && y > 0; y--) {
        uint8_t *row = pixels + (y - 1) * width * RUNNER_RGBA;
        for (size_t x = 0; x < width; x++)
            memmove(row + x * RUNNER_RGB, row + x * RUNNER_RGBA, RUNNER_RGB);
        ok = fwrite(row, RUNNER_RGB, width, file) == width;
    }
    free(pixels);
    return file && fclose(file) == 0 && ok ? RUNNER_OK : RUNNER_ERR_CAPTURE;
}

static void runner_string(const char *text)
{
    assert(text);
    size_t len = strlen(text);
    putchar('"');
    for (size_t i = 0; i < len; i++) {
        unsigned char value = (unsigned char)text[i];
        if (value < RUNNER_SPACE)
            printf("\\u%04x", (unsigned)value);
        else {
            if (value == '"' || value == '\\')
                putchar('\\');
            putchar(value);
        }
    }
    putchar('"');
}

static void runner_identity(void)
{
    assert(run.assets && run.config.scene);
    assert(run.config.window);
    const runner_config_t *cfg = &run.config;
    printf("{\"version\":1,\"revision\":");
    runner_string(NN3D_REVISION);
    printf(",\"target\":");
    runner_string(NN3D_TARGET);
    printf(",\"build\":");
    runner_string(NN3D_BUILD);
    printf(",\"device\":");
    runner_string(render_device_name());
    printf(",\"resolution_px\":[%" PRId32 ",%" PRId32 "],\"vsync\":%s,\"scene\":",
           run.width, run.height, window_has_vsync(cfg->window) ? "true" : "false");
    runner_string(cfg->scene);
    printf(",\"assets\":{");
    for (size_t i = 0; i < cfg->asset_count; i++) {
        if (i)
            putchar(',');
        runner_string(cfg->assets[i]);
        printf(":\"%016" PRIx64 "\"", run.assets[i]);
    }
    printf("},\"initial_scene_hash\":\"%016" PRIx64 "\",\"action_ids\":[", run.initial);
    for (size_t i = 0; i < run.count; i++)
        printf("%s%" PRIu32, i ? "," : "", run.ids[i]);
}

static void runner_settings(void)
{
    assert(run.config.simulation_hz);
    const runner_config_t *cfg = &run.config;
    printf("],\"settings\":{\"simulation_hz\":%" PRIu32, cfg->simulation_hz);
    for (size_t i = 0; i < cfg->setting_count; i++) {
        const runner_setting_t *setting = &cfg->settings[i];
        putchar(',');
        runner_string(setting->name);
        putchar(':');
        if (setting->boolean)
            fputs(setting->value != 0 ? "true" : "false", stdout);
        else
            printf("%.17g", setting->value);
    }
}

static void runner_inspector(void)
{
    assert(run.details && run.samples);
    size_t bytes = run.replay.capacity * sizeof(*run.replay.steps) +
                   run.index * (sizeof(*run.details) + sizeof(*run.samples));
    printf(",\"replay_buffer_bytes\":%zu,\"inspection\":[", bytes);
    for (size_t i = 0; i < run.index; ++i) {
        const runner_detail_t *d = &run.details[i];
        printf("%s{\"step_ns\":%" PRIu64 ",\"draw_ns\":%" PRIu64 ",\"swap_ns\":%" PRIu64,
               i ? "," : "", d->step_ns, d->draw_ns, d->swap_ns);
        printf(",\"program_binds\":%" PRIu64 ",\"texture_binds\":%" PRIu64,
               d->program_binds, d->texture_binds);
        printf(",\"stream_bytes\":%" PRIu64 ",\"hud_draws\":%" PRIu64 ",\"hud_bytes\":%" PRIu64,
               d->stream_bytes, d->hud_draws, d->hud_bytes);
        printf(",\"gpu_ns\":");
        if (d->gpu_fresh)
            printf("%" PRIu64, d->gpu_ns);
        else
            fputs("null", stdout);
        putchar('}');
    }
    putchar(']');
}

static runner_status_t runner_report(void)
{
    assert(run.samples);
    assert(run.index == run.replay.count);
    runner_identity();
    runner_settings();
    printf("},\"gameplay_hashes\":[");
    for (size_t i = 0; i < run.index; i++)
        printf("%s\"%016" PRIx64 "\"", i ? "," : "", run.samples[i].hash);
    printf("],\"frame_times_ns\":[");
    for (size_t i = 0; i < run.index; i++)
        printf("%s%" PRIu64, i ? "," : "", run.samples[i].duration);
    printf("],\"swap_intervals_ns\":[");
    for (size_t i = 1; i < run.index; i++)
        printf("%s%" PRIu64, i > 1 ? "," : "", run.samples[i].swap - run.samples[i - 1].swap);
    printf("],\"draw_calls\":[");
    for (size_t i = 0; i < run.index; i++)
        printf("%s%" PRIu64, i ? "," : "", run.samples[i].draws);
    printf("],\"triangles\":[");
    for (size_t i = 0; i < run.index; i++)
        printf("%s%" PRIu64, i ? "," : "", run.samples[i].triangles);
    putchar(']');
    if (run.details)
        runner_inspector();
    puts("}");
    return fflush(stdout) == 0 && !ferror(stdout) ? RUNNER_OK : RUNNER_ERR_OUTPUT;
}
#endif
