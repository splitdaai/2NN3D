Only this directory includes SDL. `window.c` owns the window and GL context. `host.c` provides
the base path, clock and user files. `entry.c` implements SDL3's main callbacks, feeds events
into the game's `input_t`, and calls the four `game_*` functions. It builds as `nn3d_main` so
tests and tools can keep their own `main`.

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
A borrowed `settings_schema_t` pairs that field table with its count. Pass
the same schema to both operations. Read with `host_read_file(text, &bytes, sizeof(text), path)`
and pass those bytes to `settings_parse(schema, &line, text, bytes)`. Missing and empty files keep
the defaults. A malformed file reports the first bad line and changes no fields. Preserve
a file that returns `SETTINGS_ERR_VERSION` so a newer build can read it.

Save the bytes reported by `settings_format(schema, text, &bytes, sizeof(text))` with
`host_write_file`. The host closes a temporary file beside the destination before
replacing it with
[`SDL_RenamePath`](https://wiki.libsdl.org/SDL3/SDL_RenamePath).

**Browser storage is session-only.** Check `host_storage_persistent()` before promising
that changes will survive a reload. The web target uses Emscripten's default
[MEMFS](https://emscripten.org/docs/api_reference/Filesystem-API.html#persistent-data).
An IndexedDB mount needs asynchronous loading at startup and synchronization after writes.
The synchronous host API does neither, so it returns false on the web.
