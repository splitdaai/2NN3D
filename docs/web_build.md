# Lite browser builds

A game can ship two WebGL 2 builds and choose one **before the first asset request**.
Build the normal package in one directory and its Lite counterpart in another. Keep the
same relative filenames in both. Each directory needs its own generated JavaScript,
WebAssembly, preloaded data and external textures. Reducing the Lite mesh and texture
sizes before packaging avoids allocating the full assets at startup.

Copy [web_build.mjs](../src/platform/web_build.mjs) beside the page. This example uses a classic
Emscripten script with a global `Module`, a 2 GiB device memory threshold and a
canvas with the id `canvas`. Replace the static game script tag. Avoid preloading
files from either build in the HTML.

```html
<script type="module">
    import {selectWebBuild} from './web_build.mjs';

    const build = selectWebBuild({fullDir: './', liteDir: 'lite/', maxLiteGiB: 2});
    const canvas = document.getElementById('canvas');
    window.Module = {canvas, locateFile: build.locateFile};
    const script = document.createElement('script');
    script.src = build.locateFile('game.js');
    document.body.append(script);
</script>
```

Both directory paths must end in `/`. Both are checked before selecting a package.
Paths are relative to the page's base URL. Use `build.locateFile('textures/sky.webp')`
for external assets too. Use relative filenames, since absolute paths bypass the
selected directory.

The player can force either build with `?quality=lite` or `?quality=full`. Otherwise
a positive `navigator.deviceMemory` at or below the configured threshold selects Lite.
A missing hint or omitted threshold keeps the normal build.
A settings button can call `build.restart('lite')` or `build.restart('full')` to
reload with that choice.

## Recovery

For games that can restart after WebGL context loss, call
`build.watchContext(canvas, {stop, failed})` once before adding the script.
Supply a synchronous `stop` callback to stop the game and a `failed` callback to show a retry
button that calls `build.restart('lite')`. The normal build restarts in Lite.
A loss in Lite calls `failed` without reloading. Restarts retain other query parameters,
the fragment and history state.
Save any required in-memory progress before restarting.
