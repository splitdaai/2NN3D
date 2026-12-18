// Stage only the terrain shard before C opens it through stdio.
async function roverStageAsset(path, expectedBytes) {
    try {
        const url = Module['locateFile'] ? Module['locateFile'](path, scriptDirectory)
                                         : scriptDirectory + path;
        const request = await fetch(url, {signal: AbortSignal.timeout(15000)});
        if (!request.ok || !request.body) {
            throw new Error('Asset request failed: ' + request.status);
        }
        const reader = request.body.getReader();
        const bytes = new Uint8Array(expectedBytes);
        let used = 0;
        try {
            for (;;) {
                const {done, value} = await reader.read();
                if (done) break;
                if (value.length > expectedBytes - used) {
                    reader.cancel().catch(() => {});
                    throw new Error('Asset exceeds its expected length');
                }
                bytes.set(value, used);
                used += value.length;
            }
        } finally {
            reader.releaseLock();
        }
        if (used !== expectedBytes) throw new Error('Asset ended before its expected length');
        FS.mkdirTree('/' + path.slice(0, path.lastIndexOf('/')));
        FS.writeFile('/' + path, bytes);
    } catch (error) {
        throw new Error('Cannot open ' + path + '. ' + error.message);
    }
}

function roverReportAssetFailure(error) {
    const message = error.message + ' Reload the page to try again.';
    if (typeof document !== 'undefined') {
        // Keep this separate from Emscripten's transient download status.
        const alert = document.createElement('div');
        alert.setAttribute('role', 'alert');
        alert.textContent = message;
        Object.assign(alert.style, {
            position: 'fixed',
            inset: '0 0 auto',
            zIndex: '1',
            padding: '1em',
            color: '#fff',
            background: '#630e0e',
        });
        document.body.appendChild(alert);
    }
    abort(message);
}

Module['preRun'] = [...(Module['preRun'] || []), function () {
    const path = 'assets/textures/terrain.pack';
    const dependency = 'rover-terrain-pack';
    addRunDependency(dependency);
    roverStageAsset(path, roverTerrainBytes)
        .then(() => removeRunDependency(dependency))
        .catch(roverReportAssetFailure);
}];
