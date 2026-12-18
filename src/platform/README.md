Only this directory includes SDL. `window.c` owns the window and GL context. `host.c` provides
the base path, clock and user files. `entry.c` implements SDL3's main callbacks, feeds events
into the game's `input_t`, and calls the four `game_*` functions. It builds as `nn3d_main` so
tests and tools can keep their own `main`. `audio.c` queues sounds for the SDL playback stream.
For [native replay comparisons](../../docs/run-comparison.md), `runner.c` validates the command
line, runs the game's fixed-step callbacks and writes the JSON record.

## Shipped asset packs

Use `host_base_path` and `path_join` to locate an
[asset pack](../../README.md#loading-an-asset-pack) beside the native executable.
On the web, preload the pack or fetch it during Emscripten's `preRun` and hold startup
until it is staged in the virtual filesystem. The game can then open the staged path
with the same file API as on native builds.

## User files

Pass stable organisation and application names to [`host_user_path`](../../include/nn3d/host.h).
It creates the [SDL preferences directory](https://wiki.libsdl.org/SDL3/SDL_GetPrefPath).
Use `path_join` to append a game-owned filename. Keep `host_base_path` for shipped assets.

For settings, define a `static const settings_rule_t` table with a key and optional
validation predicate per entry. Pair each rule with a writable buffer and seed the
buffers in [`settings_field_t`](../../include/nn3d/settings.h) with defaults.
A borrowed `settings_schema_t` pairs that field table with its count.

For small preferences on native and web, keep a [`preferences_t`](../../include/nn3d/preferences.h)
in the game. Set `organization`, `application` and `filename` in a `preferences_cfg_t`.
Call `preferences_load(&prefs, schema, cfg)` at startup. Check game-specific relationships
between fields before applying them. Call `preferences_save(&prefs, schema)` with the same
rules when a setting changes. Both return `PREFERENCES_OK` on success. Check `prefs.persistent`
before promising that settings survive a restart. A missing file allows the first save.
Use `preferences_can_save(&prefs)` to distinguish a fresh session from disabled storage.
Failures disable further writes until reload and leave gameplay in memory.

The platform resolves the path and handles storage. The [core document helper](../core/preferences.c)
accepts up to 4096 bytes. Each save validates the latest stored text and retains
unknown lines. Changes to previously read known lines, even line endings, block
the write to avoid overwriting another session. The final read and write are separate
host calls and cannot exclude a simultaneous writer.

For direct control over file size or error reporting, read with
`host_read_preferences(text, &bytes, sizeof(text), path)`
and pass those bytes to `settings_parse(schema, &line, text, bytes)`. Missing and empty files keep
the defaults. A malformed file reports the first bad line and changes no fields. Preserve
a file that returns `SETTINGS_ERR_VERSION` so a newer build can read it.

Save the bytes reported by `settings_format(schema, text, &bytes, sizeof(text))` with
`host_write_preferences(path, text, bytes)`. On native platforms these calls use
`host_read_file` and `host_write_file`. The host closes a temporary file beside the destination
before replacing it with
[`SDL_RenamePath`](https://wiki.libsdl.org/SDL3/SDL_RenamePath).

On the web, the preference calls use the current origin's `localStorage` under
`nn3d:` followed by the user path. Use them for small, infrequently changed UTF-8 settings.
Writes are synchronous and check the stored value before returning success. The browser
or user can still clear site data. If reading, parsing or saving fails, keep changes
in memory for this session and leave stored data alone.

Ordinary web files still use Emscripten's session-only
[MEMFS](https://emscripten.org/docs/api_reference/Filesystem-API.html#persistent-data),
so `host_storage_persistent()` returns false on the web.
